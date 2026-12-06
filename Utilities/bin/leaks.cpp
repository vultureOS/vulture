/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ProcessReport.h"
#include <Kernel/API/POSIX/profile.h>
#include <LibBase/QuickSort.h>
#include <LibDebug/Leaks.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/vm_statistics.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// leaks [-q] [--nostacks] [--nosources] pid | partial-process-name
// leaks [options] --atExit -- command [arguments]
//
// What a process has leaked, as a Mac's leaks says it: the blocks malloc gave it that nothing it can still reach points
// to. The process is stopped while its memory and registers are read, then let go. With MallocStackLogging set in the
// process's environment, each leak is shown under where it was asked for. --atExit runs the command and looks when it
// ends. The status is 0 if nothing was leaked, 1 if something was, and 255 if leaks couldn't look
// (Documentation/Profiling.md).

using namespace ProcessReport;

namespace {

constexpr int error_status = 255;
constexpr size_t read_size = 64 * 1024;
// What VULTURE_PT_IO moves at once.
constexpr size_t most_read_at_once = 16 * 1024 * 1024;
// What VULTURE_PT_THREADS and VULTURE_PT_REGIONS are first given room for.
constexpr size_t first_room = 64;
#if defined(__x86_64__)
// Below the stack pointer, what a function that calls nothing may use without moving it.
constexpr u64 red_zone = 128;
#else
constexpr u64 red_zone = 0;
#endif
// Set in what --atExit runs: it stops as it ends (Libraries/LibC/start.cpp).
constexpr char leaks_at_exit_variable[] = "__VULTURE_LEAKS_AT_EXIT";

struct Options {
    bool quiet { false };
    bool stacks { true };
    bool sources { true };
    bool help { false };
    char const* target { nullptr };
    // After --atExit --.
    char** command { nullptr };
};

[[gnu::format(printf, 1, 2)]] void say(char const* format, ...)
{
    fprintf(stderr, "leaks[%d]: ", getpid());
    va_list arguments;
    va_start(arguments, format);
    vfprintf(stderr, format, arguments);
    va_end(arguments);
}

// What a Mac's says last when it couldn't look.
int could_not_look()
{
    say("[fatal] mach port for process 0 not valid\n");
    return error_status;
}

void print_usage()
{
    fprintf(stderr, "leaks: Search through a process for leaked memory.\n"
                    "\n"
                    "Usage: leaks [options] pid | partial-process-name\n"
                    "       leaks [options] --atExit -- <command-and-arguments>\n"
                    "\n");
    struct Line {
        char const* option;
        char const* description;
    };
    static constexpr Line lines[] = {
        { "-h/--help", "show this helpful usage message!" },
        { "-q/--quiet", "suppress the process description header and footer" },
        { "--nostacks", "do not print backtraces, even when available" },
        { "--nosources", "do not show sourceFile:lineNumber in backtraces" },
        { "--atExit", "launch the specified command and run leaks when that process exits.\n"
                      "                                  This should be the last argument; use '--atExit -- <command-and-arguments>'" },
    };
    for (auto const& line : lines)
        fprintf(stderr, "        %-23s%s\n", line.option, line.description);
}

// "-q", "-quiet" or "--quiet", as a Mac's takes them.
bool is_option(char const* argument, char const* short_name, char const* name)
{
    if (argument[0] != '-')
        return false;
    if (short_name && strcmp(argument + 1, short_name) == 0)
        return true;
    char const* rest = argument[1] == '-' ? argument + 2 : argument + 1;
    return strcmp(rest, name) == 0;
}

Options parse_options(int argc, char** argv)
{
    Options options;
    for (int i = 1; i < argc; ++i) {
        char const* argument = argv[i];
        if (is_option(argument, nullptr, "atExit")) {
            if (i + 1 < argc && strcmp(argv[i + 1], "--") == 0)
                ++i;
            if (i + 1 < argc)
                options.command = argv + i + 1;
            break;
        }
        if (is_option(argument, "h", "help"))
            options.help = true;
        else if (is_option(argument, "q", "quiet"))
            options.quiet = true;
        else if (is_option(argument, nullptr, "nostacks"))
            options.stacks = false;
        else if (is_option(argument, nullptr, "nosources"))
            options.sources = false;
        else if (argument[0] != '-' && !options.target)
            options.target = argument;
        // Anything else is let be, as a Mac's does.
    }
    return options;
}

// The program and the libraries the process has, from what /dev/profile says first of it; none if someone's already
// profiling it.
Debug::Profile read_images(int pid)
{
    Debug::ProfileReader reader;
    int const fd = open("/dev/profile", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return move(reader.profile());
    vulture_profile_start start {};
    start.pid = pid;
    start.events = PROFILE_EVENT_SIGNPOSTS;
    if (ioctl(fd, PROFILE_START, &start) == 0) {
        Vector<u8> buffer;
        if (!buffer.try_resize(read_size).is_error()) {
            // What it says when it starts is there at once.
            for (pollfd ready { fd, POLLIN, 0 }; poll(&ready, 1, 0) > 0; ready.revents = 0) {
                ssize_t const count = read(fd, buffer.data(), buffer.size());
                if (count <= 0 || reader.add(buffer.span().slice(0, static_cast<size_t>(count))).is_error())
                    break;
            }
        }
    }
    close(fd);
    return move(reader.profile());
}

struct Memory {
    u64 start { 0 };
    Vector<u8> bytes;
};

// What leaks needs of a stopped process.
struct Snapshot {
    Vector<vulture_ptrace_thread> threads;
    // malloc's chunks (small blocks) and large blocks.
    Vector<Memory> chunks;
    Vector<Memory> large;
    // Where pointers to blocks are looked for: its data, other memory, and its stacks from where each thread is.
    Vector<Memory> roots;
    // malloc's stack logs.
    Vector<Memory> logs;
};

ErrorOr<Vector<u8>> read_memory(int pid, u64 start, u64 length)
{
    Vector<u8> bytes;
    TRY(bytes.try_resize(length));
    for (u64 done = 0; done < length;) {
        u64 const piece = min<u64>(length - done, most_read_at_once);
        vulture_ptrace_io io { VULTURE_PTRACE_READ, reinterpret_cast<void*>(start + done), bytes.data() + done, piece };
        if (ptrace(VULTURE_PT_IO, pid, &io, 0) < 0)
            return Error::from_errno(errno);
        done += piece;
    }
    return bytes;
}

// Each thread's registers, or each region; asked again with more room while there's more than there was room for.
template<typename T>
ErrorOr<Vector<T>> ask_for_all(int pid, int request)
{
    Vector<T> all;
    size_t room = first_room;
    for (;;) {
        TRY(all.try_resize(room));
        int const count = ptrace(request, pid, all.data(), static_cast<int>(room));
        if (count < 0)
            return Error::from_errno(errno);
        if (static_cast<size_t>(count) <= room) {
            TRY(all.try_resize(static_cast<size_t>(count)));
            return all;
        }
        room = static_cast<size_t>(count);
    }
}

u64 stack_pointer(vulture_thread_state const& state)
{
#if defined(__aarch64__)
    return state.sp;
#else
    return state.rsp;
#endif
}

// A stack, from below where its thread's stack pointer is (the lowest, if more than one is in it); nothing if no
// thread's is: no one's using it.
Optional<u64> in_use_from(vulture_ptrace_region const& region, Vector<vulture_ptrace_thread> const& threads)
{
    Optional<u64> lowest;
    for (auto const& thread : threads) {
        u64 const pointer = stack_pointer(thread.state);
        if (pointer < region.start || pointer > region.end)
            continue;
        u64 const from = max<u64>(region.start, pointer - min(pointer, red_zone));
        if (!lowest.has_value() || from < lowest.value())
            lowest = from;
    }
    return lowest;
}

ErrorOr<void> read_region(int pid, vulture_ptrace_region const& region, Snapshot& snapshot)
{
    constexpr int readable = PROT_READ | PROT_WRITE;
    if ((region.protection & readable) != readable || (region.flags & VULTURE_REGION_SHARED))
        return {};
    u64 start = region.start;
    Vector<Memory>* into = &snapshot.roots;
    switch (region.tag) {
    case VM_MEMORY_MALLOC_TINY:
    case VM_MEMORY_MALLOC_SMALL:
        into = &snapshot.chunks;
        break;
    case VM_MEMORY_MALLOC_LARGE:
        into = &snapshot.large;
        break;
    case VM_MEMORY_ANALYSIS_TOOL:
        into = &snapshot.logs;
        break;
    case VM_MEMORY_STACK: {
        auto const from = in_use_from(region, snapshot.threads);
        if (!from.has_value())
            return {};
        start = from.value();
        break;
    }
    default:
        break;
    }
    if (start >= region.end)
        return {};
    auto bytes = read_memory(pid, start, region.end - start);
    // Gone, or not there to be read: it can't point anywhere.
    if (bytes.is_error())
        return {};
    return into->try_append(Memory { start, bytes.release_value() });
}

ErrorOr<Snapshot> take_snapshot(int pid)
{
    Snapshot snapshot;
    snapshot.threads = TRY(ask_for_all<vulture_ptrace_thread>(pid, VULTURE_PT_THREADS));
    auto const regions = TRY(ask_for_all<vulture_ptrace_region>(pid, VULTURE_PT_REGIONS));
    for (auto const& region : regions)
        TRY(read_region(pid, region, snapshot));
    return snapshot;
}

// What's in the snapshot, as find_leaks takes it.
struct Looked {
    Vector<Debug::HeapBlock> blocks;
    Vector<Debug::RootMemory> roots;
    Vector<u64> registers;
    Optional<Debug::AllocationStacks> stacks;
};

ErrorOr<Looked> look_through(Snapshot const& snapshot)
{
    Looked looked;
    for (auto const& chunks : snapshot.chunks)
        TRY(Debug::find_chunk_blocks(chunks.bytes.span(), chunks.start, looked.blocks));
    for (auto const& large : snapshot.large)
        TRY(Debug::find_large_block(large.bytes.span(), large.start, looked.blocks));
    quick_sort(looked.blocks.span(), [](Debug::HeapBlock const& a, Debug::HeapBlock const& b) { return a.address < b.address; });
    for (auto const& root : snapshot.roots)
        TRY(looked.roots.try_append(Debug::RootMemory { root.start, root.bytes.span() }));
    for (auto const& thread : snapshot.threads) {
        auto const* words = reinterpret_cast<u64 const*>(&thread.state);
        for (size_t i = 0; i < sizeof(thread.state) / sizeof(u64); ++i)
            TRY(looked.registers.try_append(words[i]));
    }
    for (auto const& log : snapshot.logs) {
        if (auto stacks = Debug::read_allocation_stacks(log.bytes.span()); !stacks.is_error()) {
            looked.stacks = stacks.release_value();
            break;
        }
    }
    return looked;
}

ErrorOr<String> write_report(vulture_process_info const& process, Debug::Profile const& profile, Looked const& looked,
    Debug::LeakReport const& report, Options const& options)
{
    auto const identity = Debug::bundle_identity(profile.path.view(), [](StringView path) { return read_image(path); });
    Debug::ProfileSymbolizer symbolizer(profile, [](StringView path) { return read_image(path); });
    Debug::SampleSymbolizer const symbolize = [&](u64 address, bool is_return) -> Debug::ProfileSymbol const& {
        return symbolizer.symbolize(address, is_return);
    };
    bool const with_stacks = options.stacks && looked.stacks.has_value();
    StringBuilder out;
    auto header = TRY(header_for(process, profile, identity));
    auto const images = images_of(symbolizer, profile, identity, header.load_address);
    if (!options.quiet) {
        timespec now {};
        clock_gettime(CLOCK_REALTIME, &now);
        header.date_time = format_time(now.tv_sec, now.tv_nsec / 1000000);
        Debug::append_process_header(out, header, "/usr/bin/leaks"_sv);
        out.appendff("leaks Report Version: 4.0{}\n", with_stacks ? ", multi-line stacks"_sv : ""_sv);
    }
    Debug::LeaksFormatOptions format;
    if (with_stacks) {
        format.stacks = &looked.stacks.value();
        format.symbolize = &symbolize;
    }
    format.sources = options.sources;
    out.append(TRY(Debug::format_leaks(process.pid, looked.blocks, report, format)).view());
    if (with_stacks && !options.quiet) {
        out.append("\n\n"_sv);
        Debug::append_binary_images(out, images);
    }
    return String::from_view(out.view());
}

// Looks at a process that's stopped for it, lets it go, and says what it leaked.
int look_at(vulture_process_info const& process, Options const& options)
{
    auto const profile = read_images(process.pid);
    auto snapshot = take_snapshot(process.pid);
    (void)ptrace(PT_DETACH, process.pid, reinterpret_cast<void*>(1), 0);
    if (snapshot.is_error()) {
        say("leaks cannot examine process %d (%s): %s\n", process.pid, process.name, strerror(snapshot.error().code()));
        return could_not_look();
    }
    auto looked = look_through(snapshot.value());
    auto report = looked.is_error() ? ErrorOr<Debug::LeakReport>(looked.release_error())
                                    : Debug::find_leaks(looked.value().blocks, looked.value().roots, looked.value().registers);
    auto written = report.is_error() ? ErrorOr<String>(report.release_error())
                                     : write_report(process, profile, looked.value(), report.value(), options);
    if (written.is_error()) {
        say("leaks: %s\n", strerror(written.error().code()));
        return error_status;
    }
    fwrite(written.value().characters(), 1, written.value().length(), stdout);
    fflush(stdout);
    return report.value().leaked_blocks ? 1 : 0;
}

// Until it stops for SIGSTOP; whatever else it's sent on the way is passed on. False if it's ended, and how in `ended`.
bool wait_for_stop(int pid, int* ended = nullptr)
{
    for (;;) {
        int status = 0;
        if (waitpid(pid, &status, WUNTRACED) < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (WIFEXITED(status) || WIFSIGNALED(status)) {
            if (ended)
                *ended = status;
            return false;
        }
        if (!WIFSTOPPED(status))
            continue;
        if (WSTOPSIG(status) == SIGSTOP)
            return true;
        int const signal = WSTOPSIG(status) == SIGTRAP ? 0 : WSTOPSIG(status);
        if (ptrace(PT_CONTINUE, pid, reinterpret_cast<void*>(1), signal) < 0)
            return false;
    }
}

int cannot_find(char const* target)
{
    char* end = nullptr;
    (void)strtol(target, &end, 10);
    if (*target && !*end)
        say("leaks cannot examine process %s (with name like '%s') because it no longer appears to be running.\n", target, target);
    else
        say("leaks cannot find any existing process you have access to which has a name like '%s'; try running with `sudo`.\n", target);
    return could_not_look();
}

int leaks_of(Options const& options)
{
    auto const target = find_target(options.target);
    if (target.found != Found::One)
        return cannot_find(options.target);
    auto const& process = target.process;
    if (ptrace(PT_ATTACH, process.pid, nullptr, 0) < 0) {
        if (errno == ESRCH)
            return cannot_find(options.target);
        say("leaks cannot examine process %d (%s) because you do not have appropriate privileges to examine it; try running with `sudo`.\n",
            process.pid, process.name);
        return could_not_look();
    }
    if (!wait_for_stop(process.pid)) {
        say("leaks cannot examine process %d (%s) because it no longer appears to be running.\n", process.pid, process.name);
        return could_not_look();
    }
    return look_at(process, options);
}

// Runs the command, traced and told to stop as it ends; looks at it then, and lets it end.
int leaks_at_exit(Options const& options)
{
    pid_t const child = fork();
    if (child < 0) {
        say("[fatal] Unable to launch --atExit command '%s': %s\n", options.command[0], strerror(errno));
        return error_status;
    }
    if (child == 0) {
        ptrace(PT_TRACE_ME, 0, nullptr, 0);
        setenv(leaks_at_exit_variable, "1", 1);
        execvp(options.command[0], options.command);
        say("[fatal] Unable to launch --atExit command '%s': %s\n", options.command[0], strerror(errno));
        _exit(error_status);
    }
    int status = 0;
    if (!wait_for_stop(child, &status)) {
        // It couldn't be run, and has said so.
        if (WIFEXITED(status) && WEXITSTATUS(status) == error_status)
            return error_status;
        say("[fatal] process %d ended before leaks could examine it\n", child);
        return error_status;
    }
    auto const process = process_with_pid(child);
    if (!process.has_value()) {
        (void)ptrace(PT_DETACH, child, reinterpret_cast<void*>(1), 0);
        return cannot_find(options.command[0]);
    }
    int const result = look_at(process.value(), options);
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) { }
    return result;
}

}

int main(int argc, char** argv)
{
    auto const options = parse_options(argc, argv);
    if (options.help) {
        print_usage();
        return 0;
    }
    if (options.command)
        return leaks_at_exit(options);
    if (!options.target) {
        fprintf(stderr, "[invalid usage]: no process specified\n\n");
        print_usage();
        return error_status;
    }
    return leaks_of(options);
}

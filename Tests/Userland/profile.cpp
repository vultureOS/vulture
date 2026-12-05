/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/profile.h>
#include <LibDebug/Profile.h>
#include <LibSystem/Syscall.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// The kernel's profiles, and `sample`. /dev/profile watches /usr/tests/profilee, started with MallocStackLogging, and
// says where its threads were (running: most often in spin_here, by its DWARF, called from main; waiting: the thread
// named "waiter", in waiter), its signposts, the blocks it was given (where, by allocate_here, and which it freed),
// and how it ended. Only those allowed to look may, and a process has one profile at a time. And `sample` writes what
// a Mac's would of it.

namespace {

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            fprintf(stderr, "profile: line %d: %s\n", __LINE__, #condition); \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

constexpr char const* profilee = "/usr/tests/profilee";
constexpr size_t read_size = 64 * 1024;
constexpr size_t largest_file = 64 * 1024 * 1024;
constexpr unsigned every_millisecond = 1000;
constexpr uid_t someone = 501;
constexpr gid_t staff = 20;
constexpr size_t blocks = 8;
constexpr u64 smallest_block = 100;

struct Child {
    pid_t pid { -1 };
    // Its input: a byte, and it starts.
    int go { -1 };
};

Child start_profilee(char const* seconds, bool log_stacks)
{
    int input[2];
    CHECK(pipe(input) == 0);
    pid_t const pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        dup2(input[0], STDIN_FILENO);
        close(input[0]);
        close(input[1]);
        int const nothing = open("/dev/null", O_WRONLY);
        dup2(nothing, STDOUT_FILENO);
        char const* arguments[] = { "profilee", seconds, nullptr };
        char const* with_logging[] = { "MallocStackLogging=1", nullptr };
        char const* without[] = { nullptr };
        execve(profilee, const_cast<char* const*>(arguments), const_cast<char* const*>(log_stacks ? with_logging : without));
        _exit(127);
    }
    close(input[0]);
    return { pid, input[1] };
}

void finish(Child const& child, bool kill_it)
{
    if (kill_it)
        kill(child.pid, SIGKILL);
    close(child.go);
    int status = 0;
    CHECK(waitpid(child.pid, &status, 0) == child.pid);
    CHECK(kill_it || (WIFEXITED(status) && WEXITSTATUS(status) == 0));
}

Optional<Vector<u8>> read_whole(StringView path)
{
    char name[512];
    if (path.length() >= sizeof(name))
        return {};
    memcpy(name, path.characters_without_null_termination(), path.length());
    name[path.length()] = '\0';
    int const fd = open(name, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return {};
    struct stat information;
    if (fstat(fd, &information) < 0 || static_cast<size_t>(information.st_size) > largest_file) {
        close(fd);
        return {};
    }
    Vector<u8> bytes;
    CHECK(!bytes.try_resize(static_cast<size_t>(information.st_size)).is_error());
    size_t got = 0;
    while (got < bytes.size()) {
        ssize_t const now = read(fd, bytes.data() + got, bytes.size() - got);
        CHECK(now > 0);
        got += static_cast<size_t>(now);
    }
    close(fd);
    return bytes;
}

int start(int fd, pid_t pid, unsigned interval, unsigned events)
{
    vulture_profile_start request {};
    request.pid = pid;
    request.interval_microseconds = interval;
    request.events = events;
    return ioctl(fd, PROFILE_START, &request);
}

// Everything the profile says, until the process has ended and it's all been read.
Debug::Profile read_profile(int fd)
{
    Debug::ProfileReader reader;
    Vector<u8> buffer;
    CHECK(!buffer.try_resize(read_size).is_error());
    bool tried_too_small = false;
    for (;;) {
        pollfd ready { fd, POLLIN, 0 };
        CHECK(poll(&ready, 1, 30000) == 1);
        // Not even the next record fits.
        if (!tried_too_small) {
            tried_too_small = true;
            CHECK(read(fd, buffer.data(), 4) < 0 && errno == EMSGSIZE);
        }
        ssize_t const count = read(fd, buffer.data(), buffer.size());
        CHECK(count >= 0);
        if (count == 0)
            break;
        CHECK(!reader.add(buffer.span().slice(0, static_cast<size_t>(count))).is_error());
    }
    CHECK(reader.has_ended());
    return move(reader.profile());
}

bool has_function(Debug::ProfileSymbolizer& symbolizer, Vector<u64> const& frames, StringView function)
{
    for (size_t i = 0; i < frames.size(); ++i) {
        if (symbolizer.symbolize(frames[i], i != 0).function.view() == function)
            return true;
    }
    return false;
}

// What went wrong: the images, and where the first few samples were.
void describe(Debug::Profile const& profile, Debug::ProfileSymbolizer& symbolizer)
{
    for (auto const& image : profile.images)
        fprintf(stderr, "profile: image %s bias %llx start %llx end %llx offset %llx\n", image.path.characters(),
            static_cast<unsigned long long>(image.bias.value_or(~0ull)), static_cast<unsigned long long>(image.start),
            static_cast<unsigned long long>(image.end), static_cast<unsigned long long>(image.offset));
    for (auto const& range : symbolizer.image_ranges())
        fprintf(stderr, "profile: range %llx-%llx\n", static_cast<unsigned long long>(range.start), static_cast<unsigned long long>(range.end));
    size_t shown = 0;
    for (auto const& sample : profile.samples) {
        if (shown++ == 6)
            break;
        fprintf(stderr, "profile: sample thread %u (%s) %s:", sample.thread, String::from_view(profile.thread_name(sample.thread)).value().characters(),
            sample.running ? "running" : "waiting");
        for (size_t i = 0; i < sample.frames.size(); ++i) {
            auto const& symbol = symbolizer.symbolize(sample.frames[i], i != 0);
            fprintf(stderr, " %llx=%s(%s)", static_cast<unsigned long long>(sample.frames[i]), symbol.function.characters(), symbol.image.characters());
        }
        fprintf(stderr, "\n");
    }
}

void check_samples(Debug::Profile const& profile, Debug::ProfileSymbolizer& symbolizer)
{
    size_t running = 0, in_spin = 0, from_main = 0, waiting = 0;
    bool spin_has_line = false;
    for (auto const& sample : profile.samples) {
        CHECK(!sample.frames.is_empty());
        if (!sample.running) {
            if (profile.thread_name(sample.thread) == "waiter"_sv && has_function(symbolizer, sample.frames, "(anonymous namespace)::waiter"_sv))
                ++waiting;
            continue;
        }
        ++running;
        auto const& top = symbolizer.symbolize(sample.frames[0], false);
        if (top.function.view() != "spin_here"_sv)
            continue;
        ++in_spin;
        spin_has_line = spin_has_line || (top.file.view() == "profilee.cpp"_sv && top.line > 0);
        if (has_function(symbolizer, sample.frames, "main"_sv))
            ++from_main;
    }
    printf("profile: %zu samples, %zu running, %zu in spin_here (%zu from main), %zu of the waiter waiting\n", profile.samples.size(),
        running, in_spin, from_main, waiting);
    if (in_spin * 10 < running * 7 || waiting < 10)
        describe(profile, symbolizer);
    CHECK(running >= 100);
    // Nearly all the time it ran, it was in spin_here: the clock's system calls are the rest.
    CHECK(in_spin * 10 >= running * 7);
    CHECK(from_main * 10 >= in_spin * 9);
    CHECK(spin_has_line);
    CHECK(waiting >= 10);
}

void check_signposts(Debug::Profile const& profile)
{
    CHECK(profile.signposts.size() == 3);
    auto const& event = profile.signposts[0];
    auto const& begin = profile.signposts[1];
    auto const& end = profile.signposts[2];
    CHECK(event.kind == PROFILE_SIGNPOST_EVENT && event.name.view() == "Start"_sv && event.id == 0xeeeeb0b5b2b2eeeeull);
    CHECK(begin.kind == PROFILE_SIGNPOST_BEGIN && begin.name.view() == "Work"_sv);
    CHECK(end.kind == PROFILE_SIGNPOST_END && end.name.view() == "Work"_sv && end.id == begin.id);
    // Two seconds of work between them.
    CHECK(end.time - begin.time >= 1'500'000'000ull);
}

void check_allocations(Debug::Profile const& profile, Debug::ProfileSymbolizer& symbolizer)
{
    bool found[blocks] {};
    for (auto const& allocation : profile.allocations) {
        if (allocation.size < smallest_block || allocation.size >= smallest_block + blocks)
            continue;
        if (!has_function(symbolizer, allocation.frames, "allocate_here"_sv))
            continue;
        size_t const which = allocation.size - smallest_block;
        // The first four were freed; the others weren't.
        CHECK(allocation.freed.has_value() == (which < blocks / 2));
        found[which] = true;
    }
    for (bool const one : found)
        CHECK(one);
}

void profiles_a_program()
{
    auto const child = start_profilee("2", true);
    int const fd = open("/dev/profile", O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    unsigned const everything = PROFILE_EVENT_SAMPLES | PROFILE_EVENT_SIGNPOSTS | PROFILE_EVENT_ALLOCATIONS;
    CHECK(start(fd, child.pid, every_millisecond, everything) == 0);
    // Once is all, for a descriptor; and one profile is all, for a process.
    CHECK(start(fd, child.pid, every_millisecond, everything) < 0 && errno == EBUSY);
    int const other = open("/dev/profile", O_RDONLY | O_CLOEXEC);
    CHECK(start(other, child.pid, every_millisecond, everything) < 0 && errno == EBUSY);
    close(other);
    CHECK(write(child.go, "g", 1) == 1);
    auto const profile = read_profile(fd);
    close(fd);
    finish(child, false);
    CHECK(profile.pid == child.pid);
    CHECK(profile.parent == getpid());
    CHECK(profile.path.view() == StringView(profilee, strlen(profilee)));
    CHECK(profile.exit_status.has_value() && profile.exit_status.value() == 0);
    CHECK(profile.lost == 0);
    Debug::ProfileSymbolizer symbolizer(profile, [](StringView path) { return read_whole(path); });
    check_samples(profile, symbolizer);
    check_signposts(profile);
    check_allocations(profile, symbolizer);
    printf("profile: profiled profilee\n");
}

void only_who_may_look()
{
    int const fd = open("/dev/profile", O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    CHECK(start(fd, 999999, every_millisecond, PROFILE_EVENT_SAMPLES) < 0 && errno == ESRCH);
    CHECK(start(fd, getpid(), 50, PROFILE_EVENT_SAMPLES) < 0 && errno == EINVAL);
    CHECK(start(fd, getpid(), every_millisecond, 0) < 0 && errno == EINVAL);
    CHECK(start(fd, getpid(), every_millisecond, 0x80) < 0 && errno == EINVAL);
    // Not yet started: nothing to read.
    char byte;
    CHECK(read(fd, &byte, 1) < 0 && errno == EINVAL);
    close(fd);
    // What a program says of itself, with no profile to hear it.
    CHECK(System::syscall(System::Syscall::profile_event, PROFILE_EVENT_KIND_SIGNPOST_EVENT, 1, reinterpret_cast<unsigned long>("x"), 1, 0) == -ENOENT);
    // Someone else may not look at root's.
    pid_t const pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        if (setgid(staff) < 0 || setuid(someone) < 0)
            _exit(2);
        int const theirs = open("/dev/profile", O_RDONLY | O_CLOEXEC);
        _exit(theirs >= 0 && start(theirs, 1, every_millisecond, PROFILE_EVENT_SAMPLES) < 0 && errno == EPERM ? 0 : 1);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("profile: only those who may look\n");
}

char const* run(char const* command, int& status)
{
    static char output[256 * 1024];
    output[0] = '\0';
    FILE* pipe = popen(command, "r");
    CHECK(pipe);
    size_t length = 0;
    size_t got;
    while (length + 1 < sizeof(output) && (got = fread(output + length, 1, sizeof(output) - 1 - length, pipe)) > 0)
        length += got;
    output[length] = '\0';
    int const result = pclose(pipe);
    status = WIFEXITED(result) ? WEXITSTATUS(result) : 128;
    return output;
}

bool contains(char const* text, char const* part)
{
    return strstr(text, part) != nullptr;
}

void check_sample_report(char const* report, pid_t pid)
{
    char expected[512];
    snprintf(expected, sizeof(expected),
        "Analysis of sampling profilee (pid %d) every 1 millisecond\nProcess:         profilee [%d]\nPath:            /usr/tests/profilee\n", pid, pid);
    CHECK(strncmp(report, expected, strlen(expected)) == 0);
    CHECK(contains(report, "\nIdentifier:      profilee\nVersion:         ???\n"));
#if defined(__aarch64__)
    CHECK(contains(report, "\nCode Type:       ARM64\nPlatform:        vultureOS\n"));
#else
    CHECK(contains(report, "\nCode Type:       X86-64\nPlatform:        vultureOS\n"));
#endif
    snprintf(expected, sizeof(expected), "\nParent Process:  profile [%d]\nTarget Type:     live task\n", getpid());
    CHECK(contains(report, expected));
    CHECK(contains(report, "\nReport Version:  7\nAnalysis Tool:   /usr/bin/sample\n\nPhysical footprint:         "));
    CHECK(contains(report, "\nIdle exit:                  untracked\n----\n\nCall graph:\n    "));
    CHECK(contains(report, ": waiter\n"));
    CHECK(contains(report, " main  (in profilee) + "));
    CHECK(contains(report, " spin_here  (in profilee) + "));
    CHECK(contains(report, "  profilee.cpp:"));
    // What each thread was doing: spin_here is one of the tops (the waiter's read is seen as often, so either may be
    // first).
    char const* tops = strstr(report, "\nSort by top of stack, same collapsed (when >= 5):\n");
    CHECK(tops != nullptr);
    char const* images = strstr(report, "\nBinary Images:\n");
    CHECK(images != nullptr && images > tops);
    char const* spinning = strstr(tops, "\n        spin_here  (in profilee)        ");
    CHECK(spinning != nullptr && spinning < images);
    CHECK(contains(report, " profilee (*) /usr/tests/profilee\n"));
}

void sample_says_what_a_mac_would()
{
    auto const child = start_profilee("8", false);
    CHECK(write(child.go, "g", 1) == 1);
    int status = 0;
    char command[256];
    unlink("/tmp/profile.sample.txt");
    snprintf(command, sizeof(command), "/usr/bin/sample %d 1 -file /tmp/profile.sample.txt", child.pid);
    char const* said = run(command, status);
    char expected[512];
    snprintf(expected, sizeof(expected),
        "Sampling process %d for 1 second with 1 millisecond of run time between samples\nSampling completed, processing symbols...\n"
        "Sample analysis of process %d written to file /tmp/profile.sample.txt\n",
        child.pid, child.pid);
    if (status != 0 || strcmp(said, expected) != 0)
        fprintf(stderr, "profile: sample said:\n%s\n", said);
    CHECK(status == 0 && strcmp(said, expected) == 0);
    auto const written = read_whole("/tmp/profile.sample.txt"_sv);
    CHECK(written.has_value());
    Vector<u8> text;
    for (u8 const byte : written.value())
        text.append(byte);
    text.append(0);
    if (!strstr(reinterpret_cast<char const*>(text.data()), "spin_here"))
        fprintf(stderr, "profile: the report:\n%s\n", reinterpret_cast<char const*>(text.data()));
    check_sample_report(reinterpret_cast<char const*>(text.data()), child.pid);

    // By name, without -file: to /tmp, and here.
    said = run("/usr/bin/sample profilee 1", status);
    CHECK(status == 0);
    snprintf(expected, sizeof(expected), "Sample analysis of process %d written to file /tmp/profilee_", child.pid);
    CHECK(contains(said, expected));
    CHECK(contains(said, ".sample.txt\n\nAnalysis of sampling profilee"));
    CHECK(contains(said, "\nBinary Images:\n"));
    finish(child, true);

    said = run("/usr/bin/sample no-such-program-here 1 2>&1", status);
    CHECK(status == 1);
    CHECK(strcmp(said, "sample cannot find any existing process you have access to which has a name like 'no-such-program-here'; try running "
                       "with `sudo`.\n")
        == 0);
    said = run("/usr/bin/sample 2>&1", status);
    CHECK(status == 64 && strncmp(said, "Usage: sample <pid | partial-executable-name>", 45) == 0);
    printf("profile: sample\n");
}

}

int main()
{
    profiles_a_program();
    only_who_may_look();
    sample_says_what_a_mac_would();
    printf("profile: PASS\n");
    return 0;
}

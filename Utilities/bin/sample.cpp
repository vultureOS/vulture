/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "Common.h"
#include <Kernel/API/POSIX/profile.h>
#include <Kernel/API/POSIX/sysctl.h>
#include <LibCore/File.h>
#include <LibCore/SystemVersion.h>
#include <LibDebug/Identity.h>
#include <LibDebug/Profile.h>
#include <LibDebug/SampleReport.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// sample <pid | partial-executable-name> [duration [samplingInterval]] [-wait] [-mayDie] [-fullPaths] [-e] [-file filename]:
// what a process is doing, as a Mac's sample says it. Each of its threads is looked at every samplingInterval
// milliseconds (1) for duration seconds (10), or until it ends or Control-C, and their call graphs written to
// /tmp/NAME_DATE_TIME_XXXX.sample.txt, or filename, and without -file here too. -wait waits for a process of that name
// to appear; -fullPaths names images by their paths; -e opens the report in TextEditor. -mayDie changes nothing: symbols
// are read from the files, whatever becomes of the process.

extern char** environ;

namespace {

constexpr int usual_duration_seconds = 10;
constexpr int usual_interval_milliseconds = 1;
constexpr long longest_duration_seconds = 24 * 60 * 60;
constexpr long longest_interval_milliseconds = 1000;
constexpr size_t read_size = 64 * 1024;
constexpr size_t largest_image = 256 * 1024 * 1024;
// How often it looks for a process that's to appear, and at how much memory the one sampled is using.
constexpr int check_milliseconds = 100;
constexpr int usage_status = 64;

volatile sig_atomic_t s_interrupted = 0;

struct Options {
    char const* target { nullptr };
    int duration_seconds { usual_duration_seconds };
    int interval_milliseconds { usual_interval_milliseconds };
    bool wait { false };
    bool full_paths { false };
    bool open_in_editor { false };
    char const* file { nullptr };
};

void print_usage()
{
    fprintf(stderr, "Usage: sample <pid | partial-executable-name> [<duration> [<samplingInterval>]] [-wait] [-mayDie] [-fullPaths] [-e] "
                    "[-file <filename>]\n");
}

bool parse_count(char const* text, long largest, int& value)
{
    char* end = nullptr;
    long const number = strtol(text, &end, 10);
    if (!*text || *end || number < 1 || number > largest)
        return false;
    value = static_cast<int>(number);
    return true;
}

Optional<Options> parse_options(int argc, char** argv)
{
    Options options;
    int numbers = 0;
    for (int i = 1; i < argc; ++i) {
        char const* argument = argv[i];
        if (strcmp(argument, "-wait") == 0) {
            options.wait = true;
        } else if (strcmp(argument, "-fullPaths") == 0) {
            options.full_paths = true;
        } else if (strcmp(argument, "-e") == 0) {
            options.open_in_editor = true;
        } else if (strcmp(argument, "-file") == 0) {
            if (++i == argc)
                return {};
            options.file = argv[i];
        } else if (strcmp(argument, "-mayDie") == 0) {
            continue;
        } else if (argument[0] == '-') {
            return {};
        } else if (!options.target) {
            options.target = argument;
        } else if (numbers == 0 && parse_count(argument, longest_duration_seconds, options.duration_seconds)) {
            ++numbers;
        } else if (numbers == 1 && parse_count(argument, longest_interval_milliseconds, options.interval_milliseconds)) {
            ++numbers;
        } else {
            return {};
        }
    }
    if (!options.target)
        return {};
    return options;
}

Vector<vulture_process_info> all_processes()
{
    Vector<vulture_process_info> found;
    size_t length = 0;
    if (sysctlbyname("kern.proc.all", nullptr, &length, nullptr, 0) < 0)
        return found;
    // Room for some that start meanwhile.
    length += 16 * sizeof(vulture_process_info);
    Vector<vulture_process_info> room;
    MUST(room.try_resize(length / sizeof(vulture_process_info)));
    if (sysctlbyname("kern.proc.all", room.data(), &length, nullptr, 0) < 0)
        return found;
    for (size_t i = 0; i < length / sizeof(vulture_process_info); ++i) {
        room[i].name[sizeof(room[i].name) - 1] = '\0';
        found.append(room[i]);
    }
    return found;
}

Optional<vulture_process_info> process_with_pid(int pid)
{
    for (auto const& process : all_processes()) {
        if (process.pid == pid)
            return process;
    }
    return {};
}

enum class Found {
    None,
    One,
    Several,
};

struct Target {
    Found found { Found::None };
    vulture_process_info process {};
};

// By its pid, or a part of its name: the one with exactly that name, if there's more than one.
Target find_target(char const* target)
{
    char* end = nullptr;
    long const pid = strtol(target, &end, 10);
    if (*target && !*end) {
        auto const process = process_with_pid(static_cast<int>(pid));
        return process.has_value() ? Target { Found::One, process.value() } : Target {};
    }
    Target result;
    size_t matches = 0;
    for (auto const& process : all_processes()) {
        if (process.pid == getpid() || !strstr(process.name, target))
            continue;
        if (strcmp(process.name, target) == 0)
            return { Found::One, process };
        result.process = process;
        ++matches;
    }
    result.found = matches == 0 ? Found::None : matches == 1 ? Found::One : Found::Several;
    return result;
}

void sleep_milliseconds(int milliseconds)
{
    timespec const time { milliseconds / 1000, static_cast<long>(milliseconds % 1000) * 1000000 };
    nanosleep(&time, nullptr);
}

Target wait_for(char const* target)
{
    printf("Waiting for '%s' to appear...\n", target);
    fflush(stdout);
    for (;;) {
        auto const found = find_target(target);
        if (found.found != Found::None || s_interrupted) {
            if (found.found == Found::One)
                printf("%s appeared.\n", found.process.name);
            return found;
        }
        sleep_milliseconds(check_milliseconds);
    }
}

u64 milliseconds_now()
{
    timespec now {};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<u64>(now.tv_sec) * 1000 + static_cast<u64>(now.tv_nsec) / 1000000;
}

// "2026-12-05 13:45:09.123 +0530".
String format_time(time_t seconds, long milliseconds)
{
    tm local {};
    localtime_r(&seconds, &local);
    long const offset = local.tm_gmtoff / 60;
    long const size = offset < 0 ? -offset : offset;
    StringBuilder out;
    out.appendff("{}-{:02}-{:02} {:02}:{:02}:{:02}.{:03} {}{:02}{:02}", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
        local.tm_min, local.tm_sec, milliseconds, offset < 0 ? "-"_sv : "+"_sv, size / 60, size % 60);
    return MUST(String::from_view(out.view()));
}

// The records until the time's up, the process ends, or Control-C; and the most memory it was seen using.
ErrorOr<void> gather(int fd, Debug::ProfileReader& reader, Options const& options, int pid, u64& footprint, u64& peak)
{
    Vector<u8> buffer;
    TRY(buffer.try_resize(read_size));
    u64 const deadline = milliseconds_now() + static_cast<u64>(options.duration_seconds) * 1000;
    u64 next_look = 0;
    for (;;) {
        u64 const now = milliseconds_now();
        if (now >= deadline || s_interrupted)
            return {};
        if (now >= next_look) {
            if (auto const process = process_with_pid(pid); process.has_value()) {
                footprint = process->resident_bytes;
                peak = max(peak, footprint);
            }
            next_look = now + check_milliseconds;
        }
        pollfd ready { fd, POLLIN, 0 };
        int const result = poll(&ready, 1, static_cast<int>(min<u64>(deadline - now, check_milliseconds)));
        if (result < 0 && errno != EINTR)
            return Error::from_errno(errno);
        if (result <= 0)
            continue;
        ssize_t const count = read(fd, buffer.data(), buffer.size());
        if (count < 0 && errno != EINTR && errno != EAGAIN)
            return Error::from_errno(errno);
        // It's ended, and everything it said has been read.
        if (count == 0)
            return {};
        if (count > 0)
            TRY(reader.add(buffer.span().slice(0, static_cast<size_t>(count))));
    }
}

Optional<Vector<u8>> read_image(StringView path)
{
    auto bytes = Core::read_file(path, largest_image);
    if (bytes.is_error())
        return {};
    return bytes.release_value();
}

struct Described {
    Debug::SampleHeader header;
    Vector<Debug::SampleImage> images;
};

Vector<Debug::SampleImage> images_of(Debug::ProfileSymbolizer const& symbolizer, Debug::Profile const& profile,
    Optional<Debug::BundleIdentity> const& identity, u64& load_address)
{
    Vector<Debug::SampleImage> images;
    for (auto const& range : symbolizer.image_ranges()) {
        Debug::SampleImage image { range.start, range.end, MUST(String::from_view(range.name)), {}, MUST(String::from_view(range.path)) };
        if (range.path == profile.path.view()) {
            load_address = range.start;
            if (identity.has_value() && !identity->identifier.is_empty()) {
                image.name = MUST(String::from_view(identity->identifier.view()));
                image.version = MUST(String::from_view(identity->version.view()));
            }
        }
        images.append(move(image));
    }
    return images;
}

ErrorOr<Debug::SampleHeader> header_for(vulture_process_info const& process, Debug::Profile const& profile,
    Optional<Debug::BundleIdentity> const& identity, Options const& options)
{
    Debug::SampleHeader header;
    auto const name = profile.path.is_empty() ? StringView(process.name) : profile.name();
    header.process = TRY(String::from_view(name));
    header.pid = process.pid;
    header.path = TRY(String::from_view(profile.path.is_empty() ? "???"_sv : profile.path.view()));
    bool const has_identifier = identity.has_value() && !identity->identifier.is_empty();
    header.identifier = TRY(String::from_view(has_identifier ? identity->identifier.view() : name));
    if (identity.has_value() && !identity->version.is_empty()) {
        StringBuilder version;
        version.appendff("{} ({})", identity->version.view(), identity->build.view());
        header.version = TRY(String::from_view(version.view()));
    }
#if defined(__aarch64__)
    header.code_type = TRY(String::from_view("ARM64"_sv));
#else
    header.code_type = TRY(String::from_view("X86-64"_sv));
#endif
    header.platform = TRY(String::from_view("vultureOS"_sv));
    header.parent_pid = process.ppid;
    if (auto const parent = process_with_pid(process.ppid); parent.has_value())
        header.parent = TRY(String::from_view(StringView(parent->name)));
    header.launch_time = format_time(static_cast<time_t>(process.start_time), 0);
    auto const system = TRY(Core::system_version());
    StringBuilder os;
    os.appendff("{} ({})", system.train.view(), system.build.view());
    header.os_version = TRY(String::from_view(os.view()));
    header.interval_milliseconds = static_cast<u32>(options.interval_milliseconds);
    return header;
}

// /tmp/NAME_2026-12-05_134509_AbCd.sample.txt.
String report_path(StringView name, time_t now)
{
    static constexpr char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    u8 random[4] {};
    if (int const fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC); fd >= 0) {
        (void)read(fd, random, sizeof(random));
        close(fd);
    }
    tm local {};
    localtime_r(&now, &local);
    StringBuilder path;
    path.appendff("/tmp/{}_{}-{:02}-{:02}_{:02}{:02}{:02}_", name, local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
        local.tm_min, local.tm_sec);
    for (u8 const byte : random)
        path.append(letters[byte % (sizeof(letters) - 1)]);
    path.append(".sample.txt"_sv);
    return MUST(String::from_view(path.view()));
}

ErrorOr<void> write_report(char const* path, bool is_ours, StringView report)
{
    // One of our own in /tmp is new, and not where a link points.
    int const flags = O_WRONLY | O_CREAT | O_CLOEXEC | (is_ours ? O_EXCL | O_NOFOLLOW : O_TRUNC);
    int const fd = open(path, flags, 0644);
    if (fd < 0)
        return Error::from_errno(errno);
    size_t written = 0;
    while (written < report.length()) {
        ssize_t const count = write(fd, report.characters_without_null_termination() + written, report.length() - written);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            int const error = errno;
            close(fd);
            return Error::from_errno(error);
        }
        written += static_cast<size_t>(count);
    }
    if (close(fd) < 0)
        return Error::from_errno(errno);
    return {};
}

void open_in_editor(char const* path)
{
    char const* arguments[] = { "open", "-a", "TextEditor", path, nullptr };
    pid_t child = 0;
    if (posix_spawn(&child, "/usr/bin/open", nullptr, nullptr, const_cast<char* const*>(arguments), environ) == 0)
        (void)waitpid(child, nullptr, 0);
}

void on_interrupt(int)
{
    s_interrupted = 1;
}

// Control-C ends the sampling, not sample: what's been gathered is still written.
void catch_interrupts()
{
    struct sigaction action {};
    action.sa_handler = on_interrupt;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, nullptr);
}

Optional<vulture_process_info> choose_target(Options const& options)
{
    auto const target = options.wait ? wait_for(options.target) : find_target(options.target);
    if (target.found == Found::One)
        return target.process;
    if (target.found == Found::None) {
        fprintf(stderr, "sample cannot find any existing process you have access to which has a name like '%s'; try running with `sudo`.\n",
            options.target);
        return {};
    }
    fprintf(stderr, "sample: more than one process has a name like '%s':\n", options.target);
    for (auto const& process : all_processes()) {
        if (process.pid != getpid() && strstr(process.name, options.target))
            fprintf(stderr, "    %d %s\n", process.pid, process.name);
    }
    return {};
}

// Starts the profile: the descriptor it's read from, or -1, having said why.
int start_profile(vulture_process_info const& process, Options const& options)
{
    int const fd = open("/dev/profile", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        warn("sample", "/dev/profile");
        return -1;
    }
    vulture_profile_start start {};
    start.pid = process.pid;
    start.interval_microseconds = static_cast<unsigned>(options.interval_milliseconds) * 1000;
    start.events = PROFILE_EVENT_SAMPLES;
    if (ioctl(fd, PROFILE_START, &start) == 0)
        return fd;
    if (errno == EPERM || errno == EBUSY)
        fprintf(stderr, "sample cannot examine process %d (%s) for unknown reasons, even though it appears to exist; try running with `sudo`.\n",
            process.pid, process.name);
    else if (errno == ESRCH)
        fprintf(stderr, "sample cannot find any existing process you have access to which has a name like '%s'; try running with `sudo`.\n",
            options.target);
    else
        fprintf(stderr, "sample: %s\n", strerror(errno));
    close(fd);
    return -1;
}

ErrorOr<String> analyse(vulture_process_info const& process, Debug::Profile const& profile, Options const& options, String date_time,
    u64 footprint, u64 peak)
{
    auto const identity = Debug::bundle_identity(profile.path.view(), [](StringView path) { return read_image(path); });
    Debug::ProfileSymbolizer symbolizer(profile, [](StringView path) { return read_image(path); });
    auto header = TRY(header_for(process, profile, identity, options));
    header.date_time = move(date_time);
    header.footprint_bytes = footprint;
    header.peak_footprint_bytes = peak;
    auto const images = images_of(symbolizer, profile, identity, header.load_address);
    Debug::SampleSymbolizer const symbolize = [&](u64 address, bool is_return) -> Debug::ProfileSymbol const& {
        return symbolizer.symbolize(address, is_return);
    };
    return Debug::format_sample_report(header, profile, images, symbolize, { .full_paths = options.full_paths });
}

}

int main(int argc, char** argv)
{
    auto const options = parse_options(argc, argv);
    if (!options.has_value()) {
        print_usage();
        return usage_status;
    }
    catch_interrupts();
    auto const process = choose_target(options.value());
    if (!process.has_value())
        return 1;
    int const fd = start_profile(process.value(), options.value());
    if (fd < 0)
        return 1;
    timespec started {};
    clock_gettime(CLOCK_REALTIME, &started);
    int const seconds = options->duration_seconds;
    int const interval = options->interval_milliseconds;
    printf("Sampling process %d for %d second%s with %d millisecond%s of run time between samples\n", process->pid, seconds,
        seconds == 1 ? "" : "s", interval, interval == 1 ? "" : "s");
    fflush(stdout);
    Debug::ProfileReader reader;
    u64 footprint = process->resident_bytes;
    u64 peak = footprint;
    auto const gathered = gather(fd, reader, options.value(), process->pid, footprint, peak);
    close(fd);
    if (gathered.is_error()) {
        fprintf(stderr, "sample: %s\n", strerror(gathered.error().code()));
        return 1;
    }
    printf("Sampling completed, processing symbols...\n");
    fflush(stdout);
    auto const report = analyse(process.value(), reader.profile(), options.value(), format_time(started.tv_sec, started.tv_nsec / 1000000),
        footprint, peak);
    if (report.is_error()) {
        fprintf(stderr, "sample: %s\n", strerror(report.error().code()));
        return 1;
    }
    auto const path = options->file ? MUST(String::from_view(StringView(options->file))) : report_path(reader.profile().name(), started.tv_sec);
    if (auto written = write_report(path.characters(), !options->file, report.value().view()); written.is_error()) {
        fprintf(stderr, "sample: %s: %s\n", path.characters(), strerror(written.error().code()));
        return 1;
    }
    printf("Sample analysis of process %d written to file %s\n", process->pid, path.characters());
    if (!options->file)
        printf("\n%s", report.value().characters());
    if (options->open_in_editor)
        open_in_editor(path.characters());
    return 0;
}

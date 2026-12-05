/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibDebug/CrashReport.h>
#include <LibDebug/DebugInfo.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// Crash reports, from the kernel to the file a Mac would write: /dev/crashreports says of /usr/tests/debuggee's
// crash, what it was and where, each frame with its image; LibDebug finds crash_here and its line through the
// dSYM; a person sees only their own crashes there (root, everyone's); and ReportCrash --once writes the .ips in
// ~/Library/Logs/DiagnosticReports, which reads back as the same crash.

namespace {

#define CHECK(condition)                                                          \
    do {                                                                          \
        if (!(condition)) {                                                       \
            fprintf(stderr, "crashreport: line %d: %s\n", __LINE__, #condition); \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

constexpr char const* debuggee = "/usr/tests/debuggee";
constexpr char const* symbols = "/usr/tests/debuggee.dSYM/Contents/Resources/DWARF/debuggee";
constexpr char const* report_crash = "/System/Library/CoreServices/ReportCrash";
constexpr char const* home = "/tmp/crashreport-home";
constexpr char const* reports = "/tmp/crashreport-home/Library/Logs/DiagnosticReports";
// Room for the largest a report can be.
constexpr size_t report_room = 16 * 1024;
// An ordinary person, for whom root's crashes aren't there.
constexpr uid_t someone = 501;
constexpr gid_t staff = 20;
// What debuggee's crash is, as the kernel says: a null pointer written through.
constexpr int segmentation_fault = 11;
constexpr int no_page_there = 1;

Optional<Vector<u8>> read_whole(StringView path)
{
    char name[512];
    CHECK(path.length() < sizeof(name));
    memcpy(name, path.characters_without_null_termination(), path.length());
    name[path.length()] = '\0';
    int const fd = open(name, O_RDONLY);
    if (fd < 0)
        return {};
    struct stat information;
    CHECK(fstat(fd, &information) == 0);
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

// The line debuggee crashes on, from its DWARF: two below crash_here's own.
unsigned crash_line()
{
    auto bytes = read_whole(StringView(symbols, strlen(symbols)));
    CHECK(bytes.has_value());
    auto info = Debug::DebugInfo::load(bytes->span());
    CHECK(!info.is_error());
    auto const* crash = info.value()->function_named("crash_here"_sv);
    CHECK(crash != nullptr);
    return crash->declared.line + 2;
}

// Runs debuggee to its crash, as `uid`.
void crash_debuggee(uid_t uid)
{
    pid_t const child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        int const null = open("/dev/null", O_WRONLY);
        dup2(null, STDOUT_FILENO);
        if (getuid() != uid) {
            gid_t groups[] = { staff };
            if (setgroups(1, groups) < 0 || setgid(staff) < 0 || setuid(uid) < 0)
                _exit(50);
        }
        execl(debuggee, debuggee, "crash", nullptr);
        _exit(51);
    }
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
}

// One report, read whole; nothing if there wasn't one to read.
Optional<String> read_report(int fd)
{
    char buffer[report_room];
    ssize_t const got = read(fd, buffer, sizeof(buffer));
    if (got < 0 && errno == EAGAIN)
        return {};
    CHECK(got > 0);
    return MUST(String::from_view(StringView(buffer, static_cast<size_t>(got))));
}

void check_record(Debug::Crash const& crash, pid_t parent)
{
    CHECK(crash.process.view() == "debuggee"_sv);
    CHECK(crash.path.view() == StringView(debuggee, strlen(debuggee)));
    CHECK(crash.parent_pid == parent);
    CHECK(crash.uid == 0);
    CHECK(crash.signal == segmentation_fault);
    CHECK(crash.code == no_page_there);
    CHECK(Debug::exception_type(crash.signal) == "EXC_BAD_ACCESS"_sv);
    // The kernel's own account of it, as its log has it.
    CHECK(!crash.exception.is_empty());
    // The null pointer it wrote through.
    CHECK(crash.address.has_value() && crash.address.value() == 0);
    CHECK(!crash.state.is_empty());
    CHECK(crash.frames.size() >= 2);
    CHECK(crash.images.size() >= 2);
    // The program is image 0, and the crash is in it.
    CHECK(crash.images[0].path.view() == StringView(debuggee, strlen(debuggee)));
    CHECK(crash.frames[0].image.has_value() && crash.frames[0].image.value() == 0);
    auto const& image = crash.images[0];
    CHECK(crash.frames[0].address >= image.bias + image.lowest && crash.frames[0].address <= image.bias + image.highest);
}

void check_symbolicated(Debug::Crash& crash)
{
    Debug::add_source_locations(crash, [](StringView path) { return read_whole(path); });
    auto const& top = crash.frames[0];
    CHECK(top.symbol.view() == "crash_here"_sv);
    CHECK(top.source_file.view() == "debuggee.cpp"_sv);
    CHECK(top.source_line == crash_line());
    // Its caller is main, in the same file.
    CHECK(crash.frames[1].symbol.view() == "main"_sv);
    CHECK(crash.frames[1].source_file.view() == "debuggee.cpp"_sv);
    printf("crashreport: crash_here at debuggee.cpp:%u, called from main\n", top.source_line);
}

// Someone else sees nothing of root's crash, and their own all the same.
void check_only_ones_own()
{
    // Root's, between their opening and their reading.
    int ready[2];
    int go[2];
    CHECK(pipe(ready) == 0 && pipe(go) == 0);
    pid_t const child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        close(ready[0]);
        close(go[1]);
        gid_t groups[] = { staff };
        if (setgroups(1, groups) < 0 || setgid(staff) < 0 || setuid(someone) < 0)
            _exit(60);
        int const fd = open("/dev/crashreports", O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            _exit(61);
        char byte = 1;
        if (write(ready[1], &byte, 1) != 1 || read(go[0], &byte, 1) != 1)
            _exit(62);
        // Root's: passed over.
        if (read_report(fd).has_value())
            _exit(63);
        // Theirs.
        crash_debuggee(someone);
        auto report = read_report(fd);
        if (!report.has_value())
            _exit(64);
        auto crash = Debug::parse_kernel_report(report->view());
        if (crash.is_error() || crash.value().uid != someone)
            _exit(65);
        _exit(0);
    }
    close(ready[1]);
    close(go[0]);
    char byte = 0;
    CHECK(read(ready[0], &byte, 1) == 1);
    crash_debuggee(0);
    CHECK(write(go[1], &byte, 1) == 1);
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    close(ready[0]);
    close(go[1]);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        fprintf(stderr, "crashreport: someone else's reader: status %d\n", status);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("crashreport: a person reads only their own crashes\n");
}

// The one .ips file ReportCrash wrote.
String written_report()
{
    DIR* directory = opendir(reports);
    CHECK(directory != nullptr);
    String found;
    while (auto* entry = readdir(directory)) {
        StringView const name(entry->d_name, strlen(entry->d_name));
        if (!name.ends_with(".ips"_sv))
            continue;
        CHECK(found.is_empty());
        CHECK(name.starts_with("debuggee-"_sv));
        StringBuilder path;
        path.appendff("{}/{}", StringView(reports, strlen(reports)), name);
        found = MUST(String::from_view(path.view()));
    }
    closedir(directory);
    CHECK(!found.is_empty());
    return found;
}

void check_written(StringView path)
{
    struct stat information;
    auto const name = MUST(String::from_view(path));
    CHECK(stat(name.characters(), &information) == 0);
    // Only its owner's to read, as a Mac's.
    CHECK((information.st_mode & 0777) == 0600);
    auto bytes = read_whole(path);
    CHECK(bytes.has_value());
    StringView const ips(reinterpret_cast<char const*>(bytes->data()), bytes->size());
    // A Mac's .ips: a header line, then the body.
    CHECK(ips.starts_with("{\"app_name\":\"debuggee\""_sv));
    CHECK(ips.contains("\"bug_type\":\"309\""_sv));
    auto crash = Debug::from_ips(ips);
    CHECK(!crash.is_error());
    CHECK(crash.value().process.view() == "debuggee"_sv);
    CHECK(crash.value().signal == segmentation_fault);
    CHECK(crash.value().frames[0].symbol.view() == "crash_here"_sv);
    CHECK(crash.value().frames[0].source_line == crash_line());
    CHECK(!crash.value().incident.is_empty());
    // As it came, back again.
    auto again = Debug::to_ips(crash.value());
    CHECK(!again.is_error() && again.value().view() == ips);
    // And as Console shows it.
    auto translated = Debug::translate(crash.value(), ips);
    CHECK(!translated.is_error());
    CHECK(translated.value().view().contains("Exception Type:        EXC_BAD_ACCESS (SIGSEGV)"_sv));
    CHECK(translated.value().view().contains("crash_here"_sv));
}

// ReportCrash, once, with its home somewhere of the test's: what it writes reads back as the crash it was.
void check_report_crash()
{
    int pipe_ends[2];
    CHECK(pipe(pipe_ends) == 0);
    pid_t const reporter = fork();
    CHECK(reporter >= 0);
    if (reporter == 0) {
        setenv("HOME", home, 1);
        dup2(pipe_ends[1], STDOUT_FILENO);
        close(pipe_ends[0]);
        close(pipe_ends[1]);
        execl(report_crash, report_crash, "--once", nullptr);
        _exit(70);
    }
    close(pipe_ends[1]);
    // Once it's reading, so it's there for the crash.
    char said[256] {};
    size_t got = 0;
    while (got < sizeof(said) - 1 && !strstr(said, "ready\n")) {
        ssize_t const now = read(pipe_ends[0], said + got, sizeof(said) - 1 - got);
        CHECK(now > 0);
        got += static_cast<size_t>(now);
    }
    crash_debuggee(0);
    int status = 0;
    CHECK(waitpid(reporter, &status, 0) == reporter);
    close(pipe_ends[0]);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    auto const path = written_report();
    check_written(path.view());
    unlink(path.characters());
    printf("crashreport: ReportCrash wrote %s\n", path.characters());
}

// A home with no Library, as root's: ReportCrash makes what it needs. Whatever an earlier run left goes.
void make_home()
{
    CHECK(mkdir(home, 0755) == 0 || errno == EEXIST);
    DIR* directory = opendir(reports);
    if (!directory)
        return;
    while (auto* entry = readdir(directory)) {
        if (entry->d_name[0] == '.')
            continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", reports, entry->d_name);
        unlink(path);
    }
    closedir(directory);
}

}

int main()
{
    signal(SIGPIPE, SIG_IGN);
    int const fd = open("/dev/crashreports", O_RDONLY | O_NONBLOCK);
    CHECK(fd >= 0);
    // Nothing yet: each open starts from the next crash on.
    CHECK(!read_report(fd).has_value());

    crash_debuggee(0);
    auto report = read_report(fd);
    CHECK(report.has_value());
    auto parsed = Debug::parse_kernel_report(report->view());
    if (parsed.is_error()) {
        fprintf(stderr, "crashreport: %s\n", parsed.error().string_literal().characters_without_null_termination());
        return 1;
    }
    auto crash = parsed.release_value();
    check_record(crash, getpid());
    printf("crashreport: the kernel says debuggee[%d] crashed at 0x%016llx: %s\n", crash.pid,
        static_cast<unsigned long long>(crash.address.value()), crash.exception.characters());
    check_symbolicated(crash);
    // Each read, one report: there's no other.
    CHECK(!read_report(fd).has_value());
    close(fd);

    check_only_ones_own();
    make_home();
    check_report_crash();
    printf("crashreport: PASS\n");
    return 0;
}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "Reporter.h"
#include <Desktop.h>
#include <Kernel/API/POSIX/sysctl.h>
#include <LibCore/File.h>
#include <LibJSON/JSON.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <os/log.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

namespace ReportCrash {

namespace {

// Room for the most the kernel says of a crash (Kernel/Debug/CrashReports.h), and more.
constexpr size_t report_room = 16 * 1024;
// The most a program's file can be, for its DWARF to be read.
constexpr size_t largest_file = 256 * 1024 * 1024;
// Names tried for a report when one of that name is there already: NAME-1.ips and on.
constexpr int most_names = 100;
// How many of one program's reports are kept: the oldest go, so a program that crashes over and over doesn't fill
// the disk.
constexpr size_t kept_per_program = 25;

os_log_t report_log()
{
    static os_log_t const log = os_log_create("com.vulture.ReportCrash", "reports");
    return log;
}

Optional<Vector<u8>> read_whole(StringView path)
{
    auto bytes = Core::read_file(path, largest_file);
    if (bytes.is_error())
        return {};
    return bytes.release_value();
}

// What the kernel's process table calls `pid`, if it's there.
String process_name(pid_t pid)
{
    size_t length = 0;
    if (sysctlbyname("kern.proc.all", nullptr, &length, nullptr, 0) < 0)
        return {};
    length += 16 * sizeof(vulture_process_info);
    auto* processes = static_cast<vulture_process_info*>(malloc(length));
    if (!processes)
        return {};
    String found;
    if (sysctlbyname("kern.proc.all", processes, &length, nullptr, 0) == 0) {
        for (size_t i = 0; i < length / sizeof(vulture_process_info); ++i) {
            if (processes[i].pid != pid)
                continue;
            processes[i].name[sizeof(processes[i].name) - 1] = '\0';
            found = MUST(String::from_view(StringView(processes[i].name)));
            break;
        }
    }
    free(processes);
    return found;
}

// A UUID, as a Mac writes one: what the report is known by.
ErrorOr<String> new_incident()
{
    u8 bytes[16] {};
    int const fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)read(fd, bytes, sizeof(bytes));
        close(fd);
    }
    bytes[6] = static_cast<u8>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<u8>((bytes[8] & 0x3f) | 0x80);
    StringBuilder out;
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out.append('-');
        out.appendff("{:02X}", bytes[i]);
    }
    return String::from_view(out.view());
}

// When and where: now, this system, this processor.
ErrorOr<void> describe_moment(Debug::Crash& crash)
{
    timespec now {};
    clock_gettime(CLOCK_REALTIME, &now);
    crash.time = now.tv_sec;
    crash.ten_thousandths = static_cast<u32>(now.tv_nsec / 100000);
    time_t const seconds = now.tv_sec;
    tm local {};
    if (localtime_r(&seconds, &local))
        crash.utc_offset_minutes = static_cast<i32>(local.tm_gmtoff / 60);
    timespec awake {};
    clock_gettime(CLOCK_MONOTONIC, &awake);
    crash.uptime_seconds = static_cast<u64>(awake.tv_sec);
    utsname system {};
    uname(&system);
    StringBuilder train;
    train.appendff("vultureOS {}", StringView(system.release));
    crash.os_train = TRY(String::from_view(train.view()));
    // A build's name, as sw_vers says it: the version with each dot an A.
    StringBuilder build;
    for (char const c : StringView(system.release))
        build.append(c == '.' ? 'A' : c);
    crash.os_build = TRY(String::from_view(build.view()));
#if defined(__aarch64__)
    crash.cpu_type = TRY(String::from_view("ARM-64"_sv));
#else
    crash.cpu_type = TRY(String::from_view("X86-64"_sv));
#endif
    crash.incident = TRY(new_incident());
    crash.parent_process = process_name(crash.parent_pid);
    return {};
}

// An application's identifier and version, from its Info.plist; a program's own name otherwise.
ErrorOr<void> describe_program(Debug::Crash& crash, Written& written)
{
    crash.identifier = TRY(String::from_view(crash.process.view()));
    if (!crash.is_application())
        return {};
    auto const path = crash.path.view();
    auto const bundle_end = path.find(".app/"_sv);
    written.bundle_path = TRY(String::from_view(path.substring_view(0, bundle_end.value() + 4)));
    auto const bundle = Desktop::read_bundle(written.bundle_path.view());
    if (bundle.is_error())
        return {};
    written.application_name = TRY(String::from_view(bundle.value().name.view()));
    written.icon = TRY(String::from_view(bundle.value().icon.view()));
    if (!bundle.value().identifier.is_empty())
        crash.identifier = TRY(String::from_view(bundle.value().identifier.view()));
    StringBuilder info_path;
    info_path.appendff("{}/Contents/Info.plist", written.bundle_path.view());
    auto const bytes = read_whole(info_path.view());
    if (!bytes.has_value())
        return {};
    auto const info = JSON::parse(StringView(reinterpret_cast<char const*>(bytes->data()), bytes->size()));
    if (info.is_error() || !info.value().is_object())
        return {};
    crash.version = TRY(String::from_view(info.value().get_string("CFBundleShortVersionString"_sv).value_or(StringView {})));
    crash.bundle_version = TRY(String::from_view(info.value().get_string("CFBundleVersion"_sv).value_or(StringView {})));
    return {};
}

// ~/Library/Logs/DiagnosticReports, made if need be (root's home, for one, has no Library to begin with).
ErrorOr<String> reports_directory()
{
    struct Level {
        StringView name;
        mode_t mode;
    };
    static constexpr Level levels[] = { { "/Library"_sv, 0755 }, { "/Logs"_sv, 0755 }, { "/DiagnosticReports"_sv, 0700 } };
    StringBuilder path;
    path.append(Desktop::home_directory().view());
    String directory;
    for (auto const& level : levels) {
        path.append(level.name);
        directory = TRY(String::from_view(path.view()));
        if (mkdir(directory.characters(), level.mode) < 0 && errno != EEXIST)
            return Error::from_errno(errno);
    }
    return directory;
}

// "debuggee-2026-12-05-120102.ips" and "debuggee-2026-12-05-120102-1.ips" are debuggee's.
bool is_report_of(StringView file, StringView process)
{
    return file.length() > process.length() + 1 && file.starts_with(process) && file[process.length()] == '-'
        && file[process.length() + 1] >= '0' && file[process.length() + 1] <= '9' && file.ends_with(".ips"_sv);
}

struct Kept {
    String path;
    timespec modified {};
};

bool is_older(timespec const& a, timespec const& b)
{
    return a.tv_sec < b.tv_sec || (a.tv_sec == b.tv_sec && a.tv_nsec < b.tv_nsec);
}

// All but the newest `kept_per_program` of `process`'s reports in `directory`, gone.
void prune(StringView directory, StringView process)
{
    auto const name = MUST(String::from_view(directory));
    DIR* listing = opendir(name.characters());
    if (!listing)
        return;
    Vector<Kept> reports;
    while (auto* entry = readdir(listing)) {
        StringView const file(entry->d_name, strlen(entry->d_name));
        if (!is_report_of(file, process))
            continue;
        StringBuilder path;
        path.appendff("{}/{}", directory, file);
        struct stat information;
        auto full = MUST(String::from_view(path.view()));
        if (lstat(full.characters(), &information) < 0 || !S_ISREG(information.st_mode))
            continue;
        reports.append({ move(full), information.st_mtim });
    }
    closedir(listing);
    while (reports.size() > kept_per_program) {
        size_t oldest = 0;
        for (size_t i = 1; i < reports.size(); ++i) {
            if (is_older(reports[i].modified, reports[oldest].modified))
                oldest = i;
        }
        if (unlink(reports[oldest].path.characters()) < 0)
            os_log(report_log(), "Couldn't remove an old report, %s: %s", reports[oldest].path.characters(), strerror(errno));
        reports.remove(oldest);
    }
}

// Written where no report is yet: NAME.ips, or NAME-1.ips and on.
ErrorOr<String> write_report(Debug::Crash const& crash, StringView ips)
{
    auto const directory = TRY(reports_directory());
    auto const name = TRY(Debug::report_file_name(crash));
    auto const stem = name.view().substring_view(0, name.view().length() - 4);
    for (int attempt = 0; attempt < most_names; ++attempt) {
        StringBuilder path;
        if (attempt == 0)
            path.appendff("{}/{}", directory.view(), name.view());
        else
            path.appendff("{}/{}-{}.ips", directory.view(), stem, attempt);
        auto full = TRY(String::from_view(path.view()));
        int const fd = open(full.characters(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 && errno == EEXIST)
            continue;
        if (fd < 0)
            return Error::from_errno(errno);
        size_t done = 0;
        while (done < ips.length()) {
            ssize_t const now = write(fd, ips.characters_without_null_termination() + done, ips.length() - done);
            if (now <= 0) {
                int const error = errno;
                close(fd);
                (void)unlink(full.characters());
                return Error::from_errno(error);
            }
            done += static_cast<size_t>(now);
        }
        close(fd);
        prune(directory.view(), crash.process.view());
        return full;
    }
    return Error::from_errno(EEXIST);
}

}

ErrorOr<Optional<Written>> take_one(int crash_reports)
{
    char buffer[report_room];
    ssize_t const got = read(crash_reports, buffer, sizeof(buffer));
    if (got < 0) {
        if (errno == EAGAIN || errno == EINTR)
            return Optional<Written> {};
        return Error::from_errno(errno);
    }
    if (got == 0)
        return Optional<Written> {};
    Written written;
    written.crash = TRY(Debug::parse_kernel_report({ buffer, static_cast<size_t>(got) }));
    auto& crash = written.crash;
    TRY(describe_moment(crash));
    TRY(describe_program(crash, written));
    Debug::add_source_locations(crash, [](StringView path) { return read_whole(path); });
    auto const ips = TRY(Debug::to_ips(crash));
    written.path = TRY(write_report(crash, ips.view()));
    os_log(report_log(), "Saved crash report for %s[%d] version %s to %s", crash.process.characters(), crash.pid,
        crash.version.is_empty() ? "???" : crash.version.characters(), written.path.characters());
    return Optional<Written>(move(written));
}

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "Reports.h"
#include <Desktop.h>
#include <LibBase/QuickSort.h>
#include <LibCore/File.h>
#include <LibDebug/CrashReport.h>
#include <LibJSON/JSON.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Console {

namespace {

// The most of a report Console shows.
constexpr size_t largest_report = 4 * 1024 * 1024;
// An .ips file's header, the first line, is never longer than this.
constexpr size_t largest_header = 4096;
// The most of a kind listed: the newest.
constexpr size_t most_listed = 1000;
// What a Mac's crash reports say they are.
constexpr StringView crash_bug_type = "309"_sv;

// Where a Mac keeps them: the person's own, then the system's.
constexpr StringView system_logs = "/Library/Logs"_sv;

StringView extension_of(StringView name)
{
    auto const dot = name.find_last('.');
    return dot.has_value() ? name.substring_view(dot.value() + 1) : StringView {};
}

// "debuggee-2026-12-05-120102.ips" is debuggee's: up to the date.
StringView process_of(StringView name)
{
    for (size_t i = 0; i + 1 < name.length(); ++i) {
        if (name[i] == '-' && name[i + 1] >= '0' && name[i + 1] <= '9')
            return name.substring_view(0, i);
    }
    auto const dot = name.find_last('.');
    return dot.has_value() ? name.substring_view(0, dot.value()) : name;
}

// An .ips file's first line, read as its header: only that much of it is read.
Optional<JSON::Value> ips_header(StringView path)
{
    auto const name = MUST(String::from_view(path));
    // Not a link, and not something that would keep Console waiting, as a pipe would.
    int const fd = open(name.characters(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return {};
    struct stat information;
    if (fstat(fd, &information) < 0 || !S_ISREG(information.st_mode)) {
        close(fd);
        return {};
    }
    char start[largest_header];
    size_t got = 0;
    while (got < sizeof(start)) {
        ssize_t const now = read(fd, start + got, sizeof(start) - got);
        if (now <= 0)
            break;
        got += static_cast<size_t>(now);
    }
    close(fd);
    StringView text(start, got);
    auto const end = text.find('\n');
    if (end.has_value())
        text = text.substring_view(0, end.value());
    auto header = JSON::parse(text);
    if (header.is_error() || !header.value().is_object())
        return {};
    return header.release_value();
}

// What an .ips header says it is.
ReportKind kind_of_header(Optional<JSON::Value> const& header)
{
    if (!header.has_value())
        return ReportKind::Diagnostic;
    return header->get_string("bug_type"_sv).value_or(StringView {}) == crash_bug_type ? ReportKind::Crash : ReportKind::Diagnostic;
}

Optional<ReportKind> kind_by_extension(StringView extension)
{
    if (extension == "spin"_sv || extension == "hang"_sv)
        return ReportKind::Spin;
    if (extension == "log"_sv)
        return ReportKind::Log;
    if (extension == "diag"_sv)
        return ReportKind::Diagnostic;
    if (extension == "core_analytics"_sv)
        return ReportKind::Analytics;
    return {};
}

String joined(StringView directory, StringView name)
{
    StringBuilder path;
    path.appendff("{}/{}", directory, name);
    return MUST(String::from_view(path.view()));
}

StringView last_component(StringView path)
{
    auto const slash = path.find_last('/');
    return slash.has_value() ? path.substring_view(slash.value() + 1) : path;
}

// Each of a kind in `directory`.
void add_from(StringView directory, ReportKind kind, Vector<ReportFile>& found)
{
    auto const name = MUST(String::from_view(directory));
    DIR* listing = opendir(name.characters());
    if (!listing)
        return;
    while (auto* entry = readdir(listing)) {
        StringView const file(entry->d_name, strlen(entry->d_name));
        if (file.starts_with('.'))
            continue;
        auto described = describe_report(joined(directory, file).view());
        if (described.has_value() && described->kind == kind)
            found.append(move(described->file));
    }
    closedir(listing);
}

void sort_newest_first(Vector<ReportFile>& reports)
{
    quick_sort(reports.span(), [](ReportFile const& a, ReportFile const& b) { return a.modified > b.modified; });
}

}

StringView report_kind_title(ReportKind kind)
{
    switch (kind) {
    case ReportKind::Crash:
        return "Crash Reports"_sv;
    case ReportKind::Spin:
        return "Spin Reports"_sv;
    case ReportKind::Log:
        return "Log Reports"_sv;
    case ReportKind::Diagnostic:
        return "Diagnostic Reports"_sv;
    case ReportKind::Analytics:
        return "Mac Analytics Data"_sv;
    }
    return {};
}

Optional<ReportKind> kind_of(StringView path)
{
    auto const extension = extension_of(path);
    if (extension != "ips"_sv)
        return kind_by_extension(extension);
    return kind_of_header(ips_header(path));
}

Optional<DescribedReport> describe_report(StringView path)
{
    auto const name = MUST(String::from_view(path));
    struct stat information;
    // The file itself: a link to one is passed over, as a Mac's Console does.
    if (lstat(name.characters(), &information) < 0 || !S_ISREG(information.st_mode))
        return {};
    auto const file = last_component(path);
    bool const is_ips = extension_of(file) == "ips"_sv;
    auto const header = is_ips ? ips_header(path) : Optional<JSON::Value> {};
    auto const kind = is_ips ? Optional<ReportKind>(kind_of_header(header)) : kind_by_extension(extension_of(file));
    if (!kind.has_value())
        return {};
    ReportFile report;
    report.process = MUST(String::from_view(process_of(file)));
    if (header.has_value())
        report.process = MUST(String::from_view(header->get_string("app_name"_sv).value_or(report.process.view())));
    report.modified = information.st_mtim.tv_sec;
    report.type = MUST(String::from_view(extension_of(file)));
    report.path = name;
    return DescribedReport { move(report), kind.value() };
}

Vector<ReportFile> list_reports(ReportKind kind)
{
    StringBuilder home_logs;
    home_logs.appendff("{}/Library/Logs", Desktop::home_directory().view());
    StringView const roots[] = { home_logs.view(), system_logs };
    Vector<ReportFile> found;
    for (auto const root : roots) {
        // Logs are kept loose; the rest, in DiagnosticReports.
        if (kind == ReportKind::Log) {
            add_from(root, kind, found);
            continue;
        }
        add_from(joined(root, "DiagnosticReports"_sv).view(), kind, found);
    }
    sort_newest_first(found);
    while (found.size() > most_listed)
        found.take_last();
    return found;
}

ErrorOr<String> report_text(StringView path)
{
    auto const bytes = TRY(Core::read_file(path, largest_report));
    StringView const text(reinterpret_cast<char const*>(bytes.data()), bytes.size());
    if (kind_of(path) != ReportKind::Crash)
        return String::from_view(text);
    auto const crash = Debug::from_ips(text);
    // One that doesn't read as a crash is shown as it is.
    if (crash.is_error())
        return String::from_view(text);
    return Debug::translate(crash.value(), text);
}

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ProcessReport.h"
#include <LibCore/File.h>
#include <LibCore/SystemVersion.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

namespace ProcessReport {

namespace {

constexpr size_t largest_image = 256 * 1024 * 1024;
// Room for processes that start between asking how many there are and asking for them.
constexpr size_t more_processes = 16;

}

Vector<vulture_process_info> all_processes()
{
    Vector<vulture_process_info> found;
    size_t length = 0;
    if (sysctlbyname("kern.proc.all", nullptr, &length, nullptr, 0) < 0)
        return found;
    length += more_processes * sizeof(vulture_process_info);
    Vector<vulture_process_info> room;
    if (room.try_resize(length / sizeof(vulture_process_info)).is_error())
        return found;
    if (sysctlbyname("kern.proc.all", room.data(), &length, nullptr, 0) < 0)
        return found;
    for (size_t i = 0; i < length / sizeof(vulture_process_info); ++i) {
        room[i].name[sizeof(room[i].name) - 1] = '\0';
        if (found.try_append(room[i]).is_error())
            break;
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

Optional<Vector<u8>> read_image(StringView path)
{
    auto bytes = Core::read_file(path, largest_image);
    if (bytes.is_error())
        return {};
    return bytes.release_value();
}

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
    Optional<Debug::BundleIdentity> const& identity)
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
    header.footprint_bytes = process.resident_bytes;
    header.peak_footprint_bytes = process.resident_bytes;
    return header;
}

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/Function.h>
#include <LibBase/String.h>
#include <LibBase/Vector.h>
#include <LibDebug/Profile.h>

// What `sample` writes, as a Mac's does: who was sampled, then each thread's call graph (a node for each address its
// samples passed through, the most first), the frames found in more than one place, the functions most often at the
// top of a stack, and the images (Documentation/Profiling.md).

namespace Debug {

struct SampleHeader {
    String process;
    i32 pid { 0 };
    String path;
    u64 load_address { 0 };
    String identifier;
    // "1.19 (377)", or "???".
    String version;
    String code_type;
    String platform;
    String parent;
    i32 parent_pid { 0 };
    // "2026-12-05 13:45:09.123 +0530".
    String date_time;
    String launch_time;
    String os_version;
    u64 footprint_bytes { 0 };
    u64 peak_footprint_bytes { 0 };
    u32 interval_milliseconds { 1 };
};

struct SampleImage {
    u64 start { 0 };
    // Past its last byte.
    u64 end { 0 };
    String name;
    // Empty: "*".
    String version;
    String path;
};

using SampleSymbolizer = Base::Function<ProfileSymbol const&(u64 address, bool is_return_address)>;

struct SampleReportOptions {
    // Each image by its path, not its name.
    bool full_paths { false };
};

ErrorOr<String> format_sample_report(SampleHeader const&, Profile const&, Vector<SampleImage> const&, SampleSymbolizer const&,
    SampleReportOptions = {});

// "31.2M": memory, as the report's footprint says it.
ErrorOr<String> format_footprint(u64 bytes);

}

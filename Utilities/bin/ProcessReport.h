/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <Kernel/API/POSIX/sysctl.h>
#include <LibBase/Optional.h>
#include <LibBase/String.h>
#include <LibBase/Vector.h>
#include <LibDebug/Identity.h>
#include <LibDebug/Profile.h>
#include <LibDebug/SampleReport.h>
#include <time.h>

// What sample and leaks share: finding the process they're to look at, and saying who it is as a Mac's report does.

namespace ProcessReport {

Vector<vulture_process_info> all_processes();
Optional<vulture_process_info> process_with_pid(int pid);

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
Target find_target(char const* target);

// "2026-12-05 13:45:09.123 +0530".
String format_time(time_t seconds, long milliseconds);

// An image's file, for its symbols; nothing if it can't be read.
Optional<Vector<u8>> read_image(StringView path);

// The images the profile saw, the program's named by its bundle if it's in one; and where the program was put.
Vector<Debug::SampleImage> images_of(Debug::ProfileSymbolizer const&, Debug::Profile const&, Optional<Debug::BundleIdentity> const&,
    u64& load_address);

// The header's lines that say who the process is (not the times, footprints or load address, which the caller knows).
ErrorOr<Debug::SampleHeader> header_for(vulture_process_info const&, Debug::Profile const&, Optional<Debug::BundleIdentity> const&);

}

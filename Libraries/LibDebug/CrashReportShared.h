/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/String.h>
#include <LibDebug/CrashReport.h>

// LibDebug's own: what CrashReportFormat.cpp and CrashReportTranslation.cpp both use.

namespace Debug::Detail {

// KERN_INVALID_ADDRESS, KERN_PROTECTION_FAILURE and KERN_MEMORY_ERROR.
constexpr u64 invalid_address = 1;
constexpr u64 protection_failure = 2;
constexpr u64 memory_error = 10;
constexpr int segmentation_access_error = 2; // SEGV_ACCERR

[[nodiscard]] bool is_arm(Crash const&);
// "SIGSEGV".
[[nodiscard]] StringView signal_name(int signal);

struct LocalTime {
    i64 year;
    unsigned month, day, hour, minute, second;
};

// When it crashed, where it crashed.
[[nodiscard]] LocalTime local_time(Crash const&);
// "2026-12-05 12:01:02.3456 +0000", with this many digits of the second.
void append_time(StringBuilder&, Crash const&, unsigned digits);
// The exception's two codes, as Mach has them.
void exception_codes(Crash const&, u64& first, u64& second);
// "KERN_INVALID_ADDRESS at 0x0000000000000000", for a bad access; nothing otherwise.
ErrorOr<String> exception_subtype(Crash const&);
// One of the processor's own registers, by name.
[[nodiscard]] Optional<u64> extra(Crash const&, StringView name);
// What an ESR says: "(Data Abort) byte write Translation fault".
ErrorOr<String> describe_esr(u64 esr);
// What a page fault's error code says: "(no mapping for user data write)".
ErrorOr<String> describe_page_fault(u64 trap, u64 error);
// Where an image starts, in the running program.
[[nodiscard]] u64 image_base(CrashImage const&);

}

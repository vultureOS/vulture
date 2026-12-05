/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/Function.h>
#include <LibBase/Optional.h>
#include <LibBase/String.h>
#include <LibBase/StringView.h>
#include <LibBase/Vector.h>

// A crash report: what the kernel says of a crash (from /dev/crashreports), with what ReportCrash adds (the time, the
// parent's name, the application's), each frame's file and line from its image's dSYM, and the two forms a Mac keeps
// it in: the .ips file in ~/Library/Logs/DiagnosticReports (a line of JSON saying what it is, then the report in JSON),
// and the translation Console shows of that.

namespace Debug {

struct CrashFrame {
    u64 address { 0 };
    // Which of the images it's in, if any.
    Optional<size_t> image;
    u64 address_in_file { 0 };
    // The function, and how far into it; empty if it isn't known.
    String symbol;
    u64 symbol_offset { 0 };
    // From DWARF, where there is some.
    String source_file;
    u32 source_line { 0 };
};

struct CrashImage {
    // Added to an address in the file for where it is in the program.
    u64 bias { 0 };
    // The addresses it takes in its file.
    u64 lowest { 0 };
    u64 highest { 0 };
    String path;
    String name;
};

struct Crash {
    // The kernel's.
    i32 pid { 0 };
    String process;
    i32 parent_pid { 0 };
    u32 uid { 0 };
    String path;
    int signal { 0 };
    // The signal's si_code.
    int code { 0 };
    String exception;
    Optional<u64> address;
    // The thread's registers, as the kernel's vulture_thread_state has them, and those it adds (far and esr, or cr2,
    // trap and error).
    Vector<u64> state;
    Vector<String> extra_names;
    Vector<u64> extra_values;
    Vector<CrashFrame> frames;
    // In the order the frames' indices count.
    Vector<CrashImage> images;

    // ReportCrash's.
    String parent_process;
    // An application's, from its Info.plist; a program's own name otherwise, and "???".
    String identifier;
    String version;
    String bundle_version;
    // "vultureOS 1.0" and "1A0".
    String os_train;
    String os_build;
    // Seconds since 1970, the ten-thousandths, and the offset from UTC in minutes, where it happened.
    i64 time { 0 };
    u32 ten_thousandths { 0 };
    i32 utc_offset_minutes { 0 };
    u64 uptime_seconds { 0 };
    // A UUID: what the report is known by.
    String incident;
    // "ARM-64" or "X86-64".
    String cpu_type;

    [[nodiscard]] bool is_application() const { return path.view().contains(".app/Contents/MacOS/"_sv); }
};

// What the kernel says, read.
[[nodiscard]] ErrorOr<Crash> parse_kernel_report(StringView);

// A whole file, or nothing: how add_source_locations reads them.
// (Base::Function: DebugInfo.h has a Debug::Function, a DWARF function.)
using FileReader = Base::Function<Optional<Vector<u8>>(StringView path)>;

// Each frame's file and line, from its image's DWARF: in IMAGE.dSYM/Contents/Resources/DWARF/NAME beside it, or the
// image itself. A library's found by its name, in /usr/lib. And a frame with no symbol, its function from there too.
void add_source_locations(Crash&, FileReader const&);

// The .ips file, and back.
[[nodiscard]] ErrorOr<String> to_ips(Crash const&);
[[nodiscard]] ErrorOr<Crash> from_ips(StringView);

// What Console shows of an .ips file: the report as people read it, then the whole of it.
[[nodiscard]] ErrorOr<String> translate(Crash const&, StringView ips);

// "Segmentation fault", as a Mac says it; the number goes after it ("Segmentation fault: 11").
[[nodiscard]] StringView signal_description(int signal);
// "EXC_BAD_ACCESS", "EXC_CRASH"...
[[nodiscard]] StringView exception_type(int signal);
// The name ~/Library/Logs/DiagnosticReports gives it: "debuggee-2026-12-05-120102.ips".
[[nodiscard]] ErrorOr<String> report_file_name(Crash const&);

}

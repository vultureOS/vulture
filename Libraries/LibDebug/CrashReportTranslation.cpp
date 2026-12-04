/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "CrashReportShared.h"
#include <Kernel/API/POSIX/signal_numbers.h>
#include <LibDebug/CrashReport.h>

// A crash report as Console shows it: as people read it, in the words and the columns a Mac's has, then the whole of
// the file.

namespace Debug {

using namespace Detail;

namespace {

// What the translation says it is: the report version of macOS 12 and later.
constexpr int report_version = 12;

// The image a frame's in, for the translation: its name, padded to the column a Mac's has.
StringView frame_image_name(Crash const& crash, CrashFrame const& frame)
{
    if (!frame.image.has_value())
        return "???"_sv;
    auto const& image = crash.images[frame.image.value()];
    // An application's own is called by its identifier.
    if (frame.image.value() == 0 && crash.is_application() && !crash.identifier.is_empty())
        return crash.identifier.view();
    return image.name.is_empty() ? "???"_sv : image.name.view();
}

void append_arm_state(StringBuilder& out, Crash const& crash)
{
    auto word = [&](size_t index) { return index < crash.state.size() ? crash.state[index] : 0; };
    auto cell = [&](StringView name, u64 value) { out.appendff(" {:>4}: {:#018x}", name, value); };
    out.append("Thread 0 crashed with ARM Thread State (64-bit):\n"_sv);
    for (size_t row = 0; row < 7; ++row) {
        out.append(' ');
        for (size_t column = 0; column < 4; ++column) {
            StringBuilder name;
            name.appendff("x{}", row * 4 + column);
            cell(name.view(), word(row * 4 + column));
        }
        out.append('\n');
    }
    out.append(' ');
    cell("x28"_sv, word(28));
    cell("fp"_sv, word(29));
    cell("lr"_sv, word(30));
    out.append("\n "_sv);
    cell("sp"_sv, word(31));
    cell("pc"_sv, word(32));
    out.appendff(" cpsr: {:#010x}\n", word(33));
    u64 const esr = extra(crash, "esr"_sv).value_or(0);
    auto const description = describe_esr(esr);
    out.append(' ');
    cell("far"_sv, extra(crash, "far"_sv).value_or(0));
    out.appendff("  esr: {:#010x} {}\n", esr, description.is_error() ? StringView {} : description.value().view());
}

void append_x86_state(StringBuilder& out, Crash const& crash)
{
    auto word = [&](size_t index) { return index < crash.state.size() ? crash.state[index] : 0; };
    auto cell = [&](StringView name, u64 value) { out.appendff("  {:>3}: {:#018x}", name, value); };
    // Indices into vulture_thread_state, in the order a Mac's report has them.
    struct Named {
        StringView name;
        size_t index;
    };
    static constexpr Named rows[4][4] = {
        { { "rax"_sv, 14 }, { "rbx"_sv, 13 }, { "rcx"_sv, 12 }, { "rdx"_sv, 11 } },
        { { "rdi"_sv, 8 }, { "rsi"_sv, 9 }, { "rbp"_sv, 10 }, { "rsp"_sv, 17 } },
        { { "r8"_sv, 7 }, { "r9"_sv, 6 }, { "r10"_sv, 5 }, { "r11"_sv, 4 } },
        { { "r12"_sv, 3 }, { "r13"_sv, 2 }, { "r14"_sv, 1 }, { "r15"_sv, 0 } },
    };
    out.append("Thread 0 crashed with X86 Thread State (64-bit):\n"_sv);
    for (auto const& row : rows) {
        for (auto const& named : row)
            cell(named.name, word(named.index));
        out.append('\n');
    }
    cell("rip"_sv, word(15));
    cell("rfl"_sv, word(16));
    cell("cr2"_sv, extra(crash, "cr2"_sv).value_or(0));
    u64 const trap = extra(crash, "trap"_sv).value_or(0);
    u64 const error = extra(crash, "error"_sv).value_or(0);
    auto const description = describe_page_fault(trap, error);
    out.appendff("\n  \nLogical CPU:     0\nError Code:      {:#010x} {}\nTrap Number:     {}\n", error,
        description.is_error() ? StringView {} : description.value().view(), trap);
}

// "Process:               Crasher [42]", and the rest of who it was, in a Mac's column.
void append_field(StringBuilder& out, StringView name, StringView value)
{
    out.appendff("{:<23}{}\n", name, value);
}

// Who crashed.
void append_who(StringBuilder& out, Crash const& crash)
{
    auto field = [&](StringView name, StringView value) { append_field(out, name, value); };
    StringBuilder process;
    process.appendff("{} [{}]", crash.process.view(), crash.pid);
    field("Process:"_sv, process.view());
    field("Path:"_sv, crash.path.view());
    field("Identifier:"_sv, crash.identifier.view());
    StringBuilder version;
    if (crash.version.is_empty())
        version.append("???"_sv);
    else
        version.appendff("{} ({})", crash.version.view(), crash.bundle_version.view());
    field("Version:"_sv, version.view());
    StringBuilder code_type;
    code_type.appendff("{} (Native)", crash.cpu_type.view());
    field("Code Type:"_sv, code_type.view());
    StringBuilder parent;
    parent.appendff("{} [{}]", crash.parent_process.is_empty() ? "???"_sv : crash.parent_process.view(), crash.parent_pid);
    field("Parent Process:"_sv, parent.view());
    StringBuilder user;
    user.appendff("{}", crash.uid);
    field("User ID:"_sv, user.view());
    out.append('\n');
}

// When, on what, and how long it had been up.
void append_when(StringBuilder& out, Crash const& crash)
{
    auto field = [&](StringView name, StringView value) { append_field(out, name, value); };
    StringBuilder time;
    append_time(time, crash, 4);
    field("Date/Time:"_sv, time.view());
    StringBuilder os;
    os.appendff("{} ({})", crash.os_train.view(), crash.os_build.view());
    field("OS Version:"_sv, os.view());
    StringBuilder report;
    report.appendff("{}", report_version);
    field("Report Version:"_sv, report.view());
    out.append('\n');
    out.appendff("Time Awake Since Boot: {} seconds\n\n", crash.uptime_seconds);
    field("Crashed Thread:"_sv, "0"_sv);
    out.append('\n');
}

// What the exception was, and what ended it.
ErrorOr<void> append_why(StringBuilder& out, Crash const& crash)
{
    auto field = [&](StringView name, StringView value) { append_field(out, name, value); };
    StringBuilder type;
    type.appendff("{} ({})", exception_type(crash.signal), signal_name(crash.signal));
    field("Exception Type:"_sv, type.view());
    auto const subtype = TRY(exception_subtype(crash));
    if (!subtype.is_empty())
        field("Exception Codes:"_sv, subtype.view());
    u64 first = 0, second = 0;
    exception_codes(crash, first, second);
    StringBuilder codes;
    codes.appendff("{:#018x}, {:#018x}", first, second);
    field("Exception Codes:"_sv, codes.view());
    out.append('\n');
    StringBuilder termination;
    termination.appendff("Namespace SIGNAL, Code {} {}: {}", crash.signal, signal_description(crash.signal), crash.signal);
    field("Termination Reason:"_sv, termination.view());
    StringBuilder terminating;
    terminating.appendff("exc handler [{}]", crash.pid);
    field("Terminating Process:"_sv, terminating.view());
    out.append("\n\n"_sv);
    return {};
}

void append_frames(StringBuilder& out, Crash const& crash)
{
    out.append("Thread 0 Crashed:\n"_sv);
    for (size_t i = 0; i < crash.frames.size(); ++i) {
        auto const& frame = crash.frames[i];
        out.appendff("{:<4}{:<30}\t{:#18x} ", i, frame_image_name(crash, frame), frame.address);
        if (frame.symbol.is_empty())
            out.append("???"_sv);
        else
            out.appendff("{} + {}", frame.symbol.view(), frame.symbol_offset);
        if (frame.source_line)
            out.appendff(" ({}:{})", frame.source_file.view(), frame.source_line);
        out.append('\n');
    }
    out.append("\n\n"_sv);
}

void append_images(StringBuilder& out, Crash const& crash)
{
    out.append("\nBinary Images:\n"_sv);
    for (size_t i = 0; i < crash.images.size(); ++i) {
        auto const& image = crash.images[i];
        u64 const base = image_base(image);
        u64 const size = image.highest - image.lowest;
        bool const own = i == 0 && crash.is_application() && !crash.identifier.is_empty();
        out.appendff("{:#18x} - {:#18x} {} ({}) {}\n", base, base + (size ? size - 1 : 0), own ? crash.identifier.view() : image.name.view(),
            own && !crash.version.is_empty() ? crash.version.view() : "*"_sv, image.path.view());
    }
}

}

ErrorOr<String> translate(Crash const& crash, StringView ips)
{
    StringBuilder out;
    out.append("-------------------------------------\nTranslated Report (Full Report Below)\n-------------------------------------\n\n"_sv);
    append_who(out, crash);
    append_when(out, crash);
    TRY(append_why(out, crash));
    append_frames(out, crash);
    if (is_arm(crash))
        append_arm_state(out, crash);
    else
        append_x86_state(out, crash);
    append_images(out, crash);
    out.append("\n-----------\nFull Report\n-----------\n\n"_sv);
    out.append(ips);
    return String::from_view(out.view());
}

}

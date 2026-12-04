/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "CrashReportShared.h"
#include <Kernel/API/POSIX/signal_numbers.h>

// What the .ips file and its translation both say: times, the exception's codes, and what the processor said.

namespace Debug::Detail {

namespace {

// A date's year, month and day from days since 1970 (Howard Hinnant's way).
void civil_from_days(i64 days, i64& year, unsigned& month, unsigned& day)
{
    days += 719468;
    i64 const era = (days >= 0 ? days : days - 146096) / 146097;
    auto const day_of_era = static_cast<unsigned>(days - era * 146097);
    unsigned const year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    unsigned const day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    unsigned const shifted_month = (5 * day_of_year + 2) / 153;
    day = day_of_year - (153 * shifted_month + 2) / 5 + 1;
    month = shifted_month < 10 ? shifted_month + 3 : shifted_month - 9;
    year = static_cast<i64>(year_of_era) + era * 400 + (month <= 2 ? 1 : 0);
}

}

bool is_arm(Crash const& crash) { return crash.cpu_type.view() == "ARM-64"_sv; }

// "SIGSEGV".
StringView signal_name(int signal)
{
    switch (signal) {
    case SIGHUP:
        return "SIGHUP"_sv;
    case SIGINT:
        return "SIGINT"_sv;
    case SIGQUIT:
        return "SIGQUIT"_sv;
    case SIGILL:
        return "SIGILL"_sv;
    case SIGTRAP:
        return "SIGTRAP"_sv;
    case SIGABRT:
        return "SIGABRT"_sv;
    case SIGFPE:
        return "SIGFPE"_sv;
    case SIGKILL:
        return "SIGKILL"_sv;
    case SIGBUS:
        return "SIGBUS"_sv;
    case SIGSEGV:
        return "SIGSEGV"_sv;
    case SIGSYS:
        return "SIGSYS"_sv;
    default:
        return "SIGTERM"_sv;
    }
}

LocalTime local_time(Crash const& crash)
{
    i64 const local = crash.time + static_cast<i64>(crash.utc_offset_minutes) * 60;
    i64 days = local / 86400;
    i64 seconds = local % 86400;
    if (seconds < 0) {
        seconds += 86400;
        --days;
    }
    LocalTime time {};
    civil_from_days(days, time.year, time.month, time.day);
    time.hour = static_cast<unsigned>(seconds / 3600);
    time.minute = static_cast<unsigned>(seconds / 60 % 60);
    time.second = static_cast<unsigned>(seconds % 60);
    return time;
}

// "2026-12-05 12:01:02.3456 +0000", with this many digits of the second.
void append_time(StringBuilder& out, Crash const& crash, unsigned digits)
{
    auto const time = local_time(crash);
    out.appendff("{}-{:02}-{:02} {:02}:{:02}:{:02}.", time.year, time.month, time.day, time.hour, time.minute, time.second);
    if (digits == 4)
        out.appendff("{:04}", crash.ten_thousandths);
    else
        out.appendff("{:02}", crash.ten_thousandths / 100);
    i32 const offset = crash.utc_offset_minutes;
    i32 const size = offset < 0 ? -offset : offset;
    out.appendff(" {}{:02}{:02}", offset < 0 ? "-"_sv : "+"_sv, size / 60, size % 60);
}

// The exception's two codes, as Mach has them.
void exception_codes(Crash const& crash, u64& first, u64& second)
{
    first = 0;
    second = 0;
    if (crash.signal == SIGSEGV) {
        first = crash.code == segmentation_access_error ? protection_failure : invalid_address;
        second = crash.address.value_or(0);
    } else if (crash.signal == SIGBUS) {
        first = memory_error;
        second = crash.address.value_or(0);
    } else if ((crash.signal == SIGTRAP || crash.signal == SIGILL) && !crash.frames.is_empty()) {
        first = 1;
        second = crash.frames[0].address;
    }
}

// "KERN_INVALID_ADDRESS at 0x0000000000000000", for a bad access; nothing otherwise.
ErrorOr<String> exception_subtype(Crash const& crash)
{
    if (crash.signal != SIGSEGV && crash.signal != SIGBUS)
        return String {};
    u64 first = 0, second = 0;
    exception_codes(crash, first, second);
    StringBuilder out;
    out.appendff("{} at {:#018x}", first == protection_failure ? "KERN_PROTECTION_FAILURE"_sv : (first == memory_error ? "KERN_MEMORY_ERROR"_sv : "KERN_INVALID_ADDRESS"_sv), second);
    return String::from_view(out.view());
}

Optional<u64> extra(Crash const& crash, StringView name)
{
    for (size_t i = 0; i < crash.extra_names.size(); ++i) {
        if (crash.extra_names[i].view() == name)
            return crash.extra_values[i];
    }
    return {};
}

// What an ESR says: "(Data Abort) byte write Translation fault".
ErrorOr<String> describe_esr(u64 esr)
{
    u64 const exception_class = (esr >> 26) & 0x3f;
    StringBuilder out;
    bool const data_abort = exception_class == 0x24 || exception_class == 0x25;
    bool const instruction_abort = exception_class == 0x20 || exception_class == 0x21;
    if (!data_abort && !instruction_abort) {
        if (exception_class == 0x3c)
            out.appendff("(Breakpoint) brk {}", esr & 0xffff);
        else if (exception_class == 0x0e)
            out.append("(Illegal Execution State)"_sv);
        else
            out.append("(Unknown)"_sv);
        return String::from_view(out.view());
    }
    out.append(data_abort ? "(Data Abort) "_sv : "(Instruction Abort) "_sv);
    if (data_abort) {
        static constexpr StringView sizes[] = { "byte"_sv, "halfword"_sv, "word"_sv, "doubleword"_sv };
        bool const valid = esr & (1u << 24);
        out.appendff("{} {} ", valid ? sizes[(esr >> 22) & 3] : sizes[0], (esr & (1u << 6)) ? "write"_sv : "read"_sv);
    }
    u64 const status = esr & 0x3f;
    if ((status & 0x3c) == 0x04)
        out.append("Translation fault"_sv);
    else if ((status & 0x3c) == 0x08)
        out.append("Access flag fault"_sv);
    else if ((status & 0x3c) == 0x0c)
        out.append("Permission fault"_sv);
    else if (status == 0x21)
        out.append("Alignment fault"_sv);
    else
        out.append("fault"_sv);
    return String::from_view(out.view());
}

// What a page fault's error code says: "(no mapping for user data write)".
ErrorOr<String> describe_page_fault(u64 trap, u64 error)
{
    if (trap != 14)
        return String {};
    StringBuilder out;
    out.appendff("({} for {} {})", (error & 1) ? "protection violation"_sv : "no mapping"_sv, (error & 4) ? "user"_sv : "kernel"_sv,
        (error & 16) ? "instruction fetch"_sv : ((error & 2) ? "data write"_sv : "data read"_sv));
    return String::from_view(out.view());
}

// Where an image starts, in the running program.
u64 image_base(CrashImage const& image) { return image.bias + image.lowest; }

}

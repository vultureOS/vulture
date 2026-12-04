/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "CrashReportShared.h"
#include <Kernel/API/POSIX/signal_numbers.h>
#include <LibDebug/CrashReport.h>
#include <LibJSON/JSON.h>

// A crash report's file, as a Mac writes it (bug type 309, "Crash"): a line of JSON saying what it is, and then the
// report as JSON, each of its members on a line of its own. What Console shows of it is CrashReportTranslation.cpp's.

namespace Debug {

using namespace Detail;

namespace {

constexpr StringView crash_bug_type = "309"_sv;
// Where the ARM thread state's x registers end, and fp and lr are.
constexpr size_t arm_general_registers = 29;
constexpr size_t x86_state_words = 18;

ErrorOr<JSON::Value> string_value(StringView text) { return JSON::Value::string(text); }

ErrorOr<JSON::Value> register_value(u64 value)
{
    auto object = JSON::Value::object();
    TRY(object.set("value"_sv, JSON::Value(static_cast<i64>(value))));
    return object;
}

ErrorOr<JSON::Value> thread_state(Crash const& crash)
{
    auto state = JSON::Value::object();
    auto word = [&](size_t index) { return index < crash.state.size() ? crash.state[index] : 0; };
    if (is_arm(crash)) {
        auto x = JSON::Value::array();
        for (size_t i = 0; i < arm_general_registers; ++i)
            TRY(x.append(TRY(register_value(word(i)))));
        TRY(state.set("x"_sv, move(x)));
        TRY(state.set("flavor"_sv, TRY(string_value("ARM_THREAD_STATE64"_sv))));
        TRY(state.set("lr"_sv, TRY(register_value(word(30)))));
        TRY(state.set("cpsr"_sv, TRY(register_value(word(33)))));
        TRY(state.set("fp"_sv, TRY(register_value(word(29)))));
        TRY(state.set("sp"_sv, TRY(register_value(word(31)))));
        auto esr = TRY(register_value(extra(crash, "esr"_sv).value_or(0)));
        TRY(esr.set("description"_sv, TRY(string_value(TRY(describe_esr(extra(crash, "esr"_sv).value_or(0))).view()))));
        TRY(state.set("esr"_sv, move(esr)));
        auto pc = TRY(register_value(word(32)));
        TRY(pc.set("matchesCrashFrame"_sv, JSON::Value(1)));
        TRY(state.set("pc"_sv, move(pc)));
        TRY(state.set("far"_sv, TRY(register_value(extra(crash, "far"_sv).value_or(0)))));
        return state;
    }
    // vulture_thread_state's order on x86-64.
    static constexpr StringView names[] = { "r15"_sv, "r14"_sv, "r13"_sv, "r12"_sv, "r11"_sv, "r10"_sv, "r9"_sv, "r8"_sv,
        "rdi"_sv, "rsi"_sv, "rbp"_sv, "rdx"_sv, "rcx"_sv, "rbx"_sv, "rax"_sv, "rip"_sv, "rflags"_sv, "rsp"_sv };
    for (size_t i = 0; i < x86_state_words; ++i) {
        auto value = TRY(register_value(word(i)));
        if (names[i] == "rip"_sv)
            TRY(value.set("matchesCrashFrame"_sv, JSON::Value(1)));
        TRY(state.set(names[i], move(value)));
    }
    TRY(state.set("cr2"_sv, TRY(register_value(extra(crash, "cr2"_sv).value_or(0)))));
    u64 const trap = extra(crash, "trap"_sv).value_or(0);
    auto trap_value = TRY(register_value(trap));
    auto const description = TRY(describe_page_fault(trap, extra(crash, "error"_sv).value_or(0)));
    if (!description.is_empty())
        TRY(trap_value.set("description"_sv, TRY(string_value(description.view()))));
    TRY(state.set("trap"_sv, move(trap_value)));
    TRY(state.set("err"_sv, TRY(register_value(extra(crash, "error"_sv).value_or(0)))));
    TRY(state.set("flavor"_sv, TRY(string_value("x86_THREAD_STATE"_sv))));
    return state;
}

ErrorOr<JSON::Value> frames(Crash const& crash)
{
    auto list = JSON::Value::array();
    for (auto const& frame : crash.frames) {
        auto object = JSON::Value::object();
        if (frame.image.has_value()) {
            auto const& image = crash.images[frame.image.value()];
            TRY(object.set("imageOffset"_sv, JSON::Value(static_cast<i64>(frame.address - image_base(image)))));
        } else {
            TRY(object.set("imageOffset"_sv, JSON::Value(static_cast<i64>(frame.address))));
        }
        if (!frame.symbol.is_empty()) {
            TRY(object.set("symbol"_sv, TRY(string_value(frame.symbol.view()))));
            TRY(object.set("symbolLocation"_sv, JSON::Value(static_cast<i64>(frame.symbol_offset))));
        }
        if (frame.image.has_value())
            TRY(object.set("imageIndex"_sv, JSON::Value(static_cast<i64>(frame.image.value()))));
        if (frame.source_line) {
            TRY(object.set("sourceLine"_sv, JSON::Value(static_cast<i64>(frame.source_line))));
            TRY(object.set("sourceFile"_sv, TRY(string_value(frame.source_file.view()))));
        }
        TRY(list.append(move(object)));
    }
    return list;
}

ErrorOr<JSON::Value> used_images(Crash const& crash)
{
    auto list = JSON::Value::array();
    for (auto const& image : crash.images) {
        auto object = JSON::Value::object();
        TRY(object.set("source"_sv, TRY(string_value("P"_sv))));
        TRY(object.set("arch"_sv, TRY(string_value(is_arm(crash) ? "arm64"_sv : "x86_64"_sv))));
        TRY(object.set("base"_sv, JSON::Value(static_cast<i64>(image_base(image)))));
        TRY(object.set("size"_sv, JSON::Value(static_cast<i64>(image.highest - image.lowest))));
        if (!image.path.is_empty())
            TRY(object.set("path"_sv, TRY(string_value(image.path.view()))));
        if (!image.name.is_empty())
            TRY(object.set("name"_sv, TRY(string_value(image.name.view()))));
        TRY(list.append(move(object)));
    }
    return list;
}

ErrorOr<JSON::Value> header(Crash const& crash)
{
    auto object = JSON::Value::object();
    StringBuilder timestamp;
    append_time(timestamp, crash, 2);
    StringBuilder os_version;
    os_version.appendff("{} ({})", crash.os_train.view(), crash.os_build.view());
    TRY(object.set("app_name"_sv, TRY(string_value(crash.process.view()))));
    TRY(object.set("timestamp"_sv, TRY(string_value(timestamp.view()))));
    TRY(object.set("app_version"_sv, TRY(string_value(crash.version.view()))));
    TRY(object.set("build_version"_sv, TRY(string_value(crash.bundle_version.view()))));
    TRY(object.set("platform"_sv, JSON::Value(1)));
    if (crash.is_application())
        TRY(object.set("bundleID"_sv, TRY(string_value(crash.identifier.view()))));
    TRY(object.set("share_with_app_devs"_sv, JSON::Value(0)));
    bool const first_party = crash.path.view().starts_with("/System/"_sv) || crash.path.view().starts_with("/usr/"_sv);
    TRY(object.set("is_first_party"_sv, JSON::Value(first_party ? 1 : 0)));
    TRY(object.set("bug_type"_sv, TRY(string_value(crash_bug_type))));
    TRY(object.set("os_version"_sv, TRY(string_value(os_version.view()))));
    TRY(object.set("roots_installed"_sv, JSON::Value(0)));
    TRY(object.set("name"_sv, TRY(string_value(crash.process.view()))));
    TRY(object.set("incident_id"_sv, TRY(string_value(crash.incident.view()))));
    return object;
}

ErrorOr<JSON::Value> exception(Crash const& crash)
{
    u64 first = 0, second = 0;
    exception_codes(crash, first, second);
    StringBuilder codes;
    codes.appendff("{:#018x}, {:#018x}", first, second);
    auto exception = JSON::Value::object();
    TRY(exception.set("codes"_sv, TRY(string_value(codes.view()))));
    auto raw = JSON::Value::array();
    TRY(raw.append(JSON::Value(static_cast<i64>(first))));
    TRY(raw.append(JSON::Value(static_cast<i64>(second))));
    TRY(exception.set("rawCodes"_sv, move(raw)));
    TRY(exception.set("type"_sv, TRY(string_value(exception_type(crash.signal)))));
    TRY(exception.set("signal"_sv, TRY(string_value(signal_name(crash.signal)))));
    auto const subtype = TRY(exception_subtype(crash));
    if (!subtype.is_empty())
        TRY(exception.set("subtype"_sv, TRY(string_value(subtype.view()))));
    return exception;
}

ErrorOr<JSON::Value> termination(Crash const& crash)
{
    auto termination = JSON::Value::object();
    TRY(termination.set("flags"_sv, JSON::Value(0)));
    TRY(termination.set("code"_sv, JSON::Value(crash.signal)));
    TRY(termination.set("namespace"_sv, TRY(string_value("SIGNAL"_sv))));
    StringBuilder indicator;
    indicator.appendff("{}: {}", signal_description(crash.signal), crash.signal);
    TRY(termination.set("indicator"_sv, TRY(string_value(indicator.view()))));
    TRY(termination.set("byProc"_sv, TRY(string_value("exc handler"_sv))));
    TRY(termination.set("byPid"_sv, JSON::Value(static_cast<i64>(crash.pid))));
    return termination;
}

// The one thread a report has: the one that crashed.
ErrorOr<JSON::Value> threads(Crash const& crash)
{
    auto thread = JSON::Value::object();
    TRY(thread.set("triggered"_sv, JSON::Value(true)));
    TRY(thread.set("id"_sv, JSON::Value(static_cast<i64>(crash.pid))));
    TRY(thread.set("threadState"_sv, TRY(thread_state(crash))));
    TRY(thread.set("frames"_sv, TRY(frames(crash))));
    auto threads = JSON::Value::array();
    TRY(threads.append(move(thread)));
    return threads;
}

// Who crashed: the process, its system, its bundle and its parent. In a Mac's order, as the rest is.
ErrorOr<void> add_process(JSON::Value& object, Crash const& crash)
{
    TRY(object.set("uptime"_sv, JSON::Value(static_cast<i64>(crash.uptime_seconds))));
    TRY(object.set("procRole"_sv, TRY(string_value(crash.is_application() ? "Foreground"_sv : "Unspecified"_sv))));
    TRY(object.set("version"_sv, JSON::Value(2)));
    TRY(object.set("userID"_sv, JSON::Value(static_cast<i64>(crash.uid))));
    auto os_version = JSON::Value::object();
    TRY(os_version.set("train"_sv, TRY(string_value(crash.os_train.view()))));
    TRY(os_version.set("build"_sv, TRY(string_value(crash.os_build.view()))));
    TRY(os_version.set("releaseType"_sv, TRY(string_value("User"_sv))));
    TRY(object.set("osVersion"_sv, move(os_version)));
    StringBuilder capture_time;
    append_time(capture_time, crash, 4);
    TRY(object.set("captureTime"_sv, TRY(string_value(capture_time.view()))));
    TRY(object.set("incident"_sv, TRY(string_value(crash.incident.view()))));
    TRY(object.set("pid"_sv, JSON::Value(static_cast<i64>(crash.pid))));
    TRY(object.set("translated"_sv, JSON::Value(false)));
    TRY(object.set("cpuType"_sv, TRY(string_value(crash.cpu_type.view()))));
    TRY(object.set("roots_installed"_sv, JSON::Value(0)));
    TRY(object.set("bug_type"_sv, TRY(string_value(crash_bug_type))));
    TRY(object.set("procName"_sv, TRY(string_value(crash.process.view()))));
    TRY(object.set("procPath"_sv, TRY(string_value(crash.path.view()))));
    if (crash.is_application()) {
        auto bundle = JSON::Value::object();
        TRY(bundle.set("CFBundleShortVersionString"_sv, TRY(string_value(crash.version.view()))));
        TRY(bundle.set("CFBundleVersion"_sv, TRY(string_value(crash.bundle_version.view()))));
        TRY(bundle.set("CFBundleIdentifier"_sv, TRY(string_value(crash.identifier.view()))));
        TRY(object.set("bundleInfo"_sv, move(bundle)));
    }
    TRY(object.set("parentProc"_sv, TRY(string_value(crash.parent_process.view()))));
    TRY(object.set("parentPid"_sv, JSON::Value(static_cast<i64>(crash.parent_pid))));
    return {};
}

// What happened to it: the exception, how it ended, its thread, and the images.
ErrorOr<void> add_outcome(JSON::Value& object, Crash const& crash)
{
    TRY(object.set("exception"_sv, TRY(exception(crash))));
    TRY(object.set("termination"_sv, TRY(termination(crash))));
    TRY(object.set("faultingThread"_sv, JSON::Value(0)));
    TRY(object.set("threads"_sv, TRY(threads(crash))));
    TRY(object.set("usedImages"_sv, TRY(used_images(crash))));
    return {};
}

ErrorOr<JSON::Value> body(Crash const& crash)
{
    auto object = JSON::Value::object();
    TRY(add_process(object, crash));
    TRY(add_outcome(object, crash));
    return object;
}

// A Mac writes "/" in a string as "\/". Nothing outside a string in JSON has one.
void append_escaping_slashes(StringBuilder& out, StringView json)
{
    for (char const c : json) {
        if (c == '/')
            out.append('\\');
        out.append(c);
    }
}

i64 integer(JSON::Value const& object, StringView key)
{
    return object.get_integer(key).value_or(0);
}

ErrorOr<String> string_member(JSON::Value const& object, StringView key)
{
    return String::from_view(object.get_string(key).value_or(StringView {}));
}

u64 register_member(JSON::Value const* state, StringView key)
{
    if (!state)
        return 0;
    auto const* value = state->get_object(key);
    return value ? static_cast<u64>(value->get_integer("value"_sv).value_or(0)) : 0;
}

ErrorOr<void> read_state(Crash& crash, JSON::Value const* state)
{
    if (is_arm(crash)) {
        auto const* x = state ? state->get_array("x"_sv) : nullptr;
        for (size_t i = 0; i < arm_general_registers; ++i)
            TRY(crash.state.try_append(x && i < x->size() ? static_cast<u64>(x->at(i).get_integer("value"_sv).value_or(0)) : 0));
        StringView const rest[] = { "fp"_sv, "lr"_sv, "sp"_sv, "pc"_sv, "cpsr"_sv };
        for (auto name : rest)
            TRY(crash.state.try_append(register_member(state, name)));
        StringView const extras[] = { "far"_sv, "esr"_sv };
        for (auto name : extras) {
            TRY(crash.extra_names.try_append(TRY(String::from_view(name))));
            TRY(crash.extra_values.try_append(register_member(state, name)));
        }
        return {};
    }
    StringView const names[] = { "r15"_sv, "r14"_sv, "r13"_sv, "r12"_sv, "r11"_sv, "r10"_sv, "r9"_sv, "r8"_sv, "rdi"_sv,
        "rsi"_sv, "rbp"_sv, "rdx"_sv, "rcx"_sv, "rbx"_sv, "rax"_sv, "rip"_sv, "rflags"_sv, "rsp"_sv };
    for (auto name : names)
        TRY(crash.state.try_append(register_member(state, name)));
    StringView const extras[] = { "cr2"_sv, "trap"_sv, "err"_sv };
    StringView const extra_names[] = { "cr2"_sv, "trap"_sv, "error"_sv };
    for (size_t i = 0; i < array_size(extras); ++i) {
        TRY(crash.extra_names.try_append(TRY(String::from_view(extra_names[i]))));
        TRY(crash.extra_values.try_append(register_member(state, extras[i])));
    }
    return {};
}

// Who crashed: the process, its system, its bundle and its parent.
ErrorOr<void> read_process(Crash& crash, JSON::Value const& report)
{
    crash.uptime_seconds = static_cast<u64>(integer(report, "uptime"_sv));
    crash.uid = static_cast<u32>(integer(report, "userID"_sv));
    if (auto const* os = report.get_object("osVersion"_sv); os) {
        crash.os_train = TRY(string_member(*os, "train"_sv));
        crash.os_build = TRY(string_member(*os, "build"_sv));
    }
    crash.incident = TRY(string_member(report, "incident"_sv));
    crash.pid = static_cast<i32>(integer(report, "pid"_sv));
    crash.cpu_type = TRY(string_member(report, "cpuType"_sv));
    crash.process = TRY(string_member(report, "procName"_sv));
    crash.path = TRY(string_member(report, "procPath"_sv));
    if (auto const* bundle = report.get_object("bundleInfo"_sv); bundle) {
        crash.version = TRY(string_member(*bundle, "CFBundleShortVersionString"_sv));
        crash.bundle_version = TRY(string_member(*bundle, "CFBundleVersion"_sv));
        crash.identifier = TRY(string_member(*bundle, "CFBundleIdentifier"_sv));
    }
    crash.parent_process = TRY(string_member(report, "parentProc"_sv));
    crash.parent_pid = static_cast<i32>(integer(report, "parentPid"_sv));
    return {};
}

// "2026-12-05 12:01:02.3456 +0000": kept as it's written, by day and offset.
void read_capture_time(Crash& crash, StringView captured)
{
    if (captured.length() < 30)
        return;
    auto field = [&](size_t start, size_t length) { return captured.substring_view(start, length).to_number<i64>().value_or(0); };
    i64 const year = field(0, 4), month = field(5, 2), day = field(8, 2);
    // Days since 1970, from the date (the inverse of civil_from_days).
    i64 const y = month <= 2 ? year - 1 : year;
    i64 const era = (y >= 0 ? y : y - 399) / 400;
    i64 const year_of_era = y - era * 400;
    i64 const day_of_year = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    i64 const day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    i64 const days = era * 146097 + day_of_era - 719468;
    i32 const offset_hours = static_cast<i32>(field(26, 2));
    i32 const offset_minutes = static_cast<i32>(field(28, 2));
    crash.utc_offset_minutes = (captured[25] == '-' ? -1 : 1) * (offset_hours * 60 + offset_minutes);
    crash.time = days * 86400 + field(11, 2) * 3600 + field(14, 2) * 60 + field(17, 2) - static_cast<i64>(crash.utc_offset_minutes) * 60;
    crash.ten_thousandths = static_cast<u32>(field(20, 4));
}

// How it ended: the signal, and from the exception's codes, the address and whether the page was there.
void read_outcome(Crash& crash, JSON::Value const& report)
{
    if (auto const* termination = report.get_object("termination"_sv); termination)
        crash.signal = static_cast<int>(integer(*termination, "code"_sv));
    if (auto const* exception = report.get_object("exception"_sv); exception) {
        auto const* raw = exception->get_array("rawCodes"_sv);
        if (raw && raw->size() == 2 && raw->at(0).is_integer() && raw->at(1).is_integer()) {
            u64 const first = static_cast<u64>(raw->at(0).as_integer());
            if (crash.signal == SIGSEGV || crash.signal == SIGBUS)
                crash.address = static_cast<u64>(raw->at(1).as_integer());
            crash.code = first == protection_failure ? segmentation_access_error : 1;
        }
    }
}

ErrorOr<void> read_images(Crash& crash, JSON::Value const& report)
{
    auto const* images = report.get_array("usedImages"_sv);
    if (!images)
        return {};
    for (size_t i = 0; i < images->size(); ++i) {
        auto const& entry = images->at(i);
        CrashImage image;
        image.bias = static_cast<u64>(integer(entry, "base"_sv));
        image.highest = static_cast<u64>(integer(entry, "size"_sv));
        image.path = TRY(string_member(entry, "path"_sv));
        image.name = TRY(string_member(entry, "name"_sv));
        TRY(crash.images.try_append(move(image)));
    }
    return {};
}

// The crashed thread's frames, each by the image it's in (when it's one the report names).
ErrorOr<void> read_frames(Crash& crash, JSON::Value const* thread)
{
    auto const* list = thread ? thread->get_array("frames"_sv) : nullptr;
    if (!list)
        return {};
    for (size_t i = 0; i < list->size(); ++i) {
        auto const& entry = list->at(i);
        CrashFrame frame;
        u64 const offset = static_cast<u64>(integer(entry, "imageOffset"_sv));
        if (auto const index = entry.get_integer("imageIndex"_sv); index.has_value() && index.value() >= 0 && static_cast<size_t>(index.value()) < crash.images.size()) {
            frame.image = static_cast<size_t>(index.value());
            frame.address = image_base(crash.images[frame.image.value()]) + offset;
            frame.address_in_file = offset;
        } else {
            frame.address = offset;
        }
        frame.symbol = TRY(string_member(entry, "symbol"_sv));
        frame.symbol_offset = static_cast<u64>(integer(entry, "symbolLocation"_sv));
        frame.source_file = TRY(string_member(entry, "sourceFile"_sv));
        frame.source_line = static_cast<u32>(integer(entry, "sourceLine"_sv));
        TRY(crash.frames.try_append(move(frame)));
    }
    return {};
}

}

ErrorOr<String> to_ips(Crash const& crash)
{
    StringBuilder out;
    append_escaping_slashes(out, TRY(TRY(header(crash)).serialize()).view());
    out.append("\n{"_sv);
    auto const report = TRY(body(crash));
    for (size_t i = 0; i < report.size(); ++i) {
        out.append(i == 0 ? "\n  \""_sv : ",\n  \""_sv);
        out.append(report.key_at(i));
        out.append("\" : "_sv);
        auto const& value = report.at(i);
        // The OS's version is set out on lines of its own, as a Mac's is; everything else on one line.
        if (report.key_at(i) == "osVersion"_sv) {
            out.append('{');
            for (size_t j = 0; j < value.size(); ++j) {
                out.append(j == 0 ? "\n    \""_sv : ",\n    \""_sv);
                out.append(value.key_at(j));
                out.append("\" : "_sv);
                append_escaping_slashes(out, TRY(value.at(j).serialize()).view());
            }
            out.append("\n  }"_sv);
            continue;
        }
        append_escaping_slashes(out, TRY(value.serialize()).view());
    }
    out.append("\n}\n"_sv);
    return String::from_view(out.view());
}

ErrorOr<Crash> from_ips(StringView text)
{
    auto const line_end = text.find('\n');
    if (!line_end.has_value())
        return Error::from_string_literal("not an .ips file");
    auto const header_value = TRY(JSON::parse(text.substring_view(0, line_end.value())));
    auto const bug_type = header_value.is_object() ? header_value.get_string("bug_type"_sv) : Optional<StringView> {};
    if (!bug_type.has_value() || bug_type.value() != crash_bug_type)
        return Error::from_string_literal("not a crash report");
    auto const report = TRY(JSON::parse(text.substring_view(line_end.value() + 1)));
    if (!report.is_object())
        return Error::from_string_literal("not an .ips file");

    Crash crash;
    TRY(read_process(crash, report));
    read_capture_time(crash, report.get_string("captureTime"_sv).value_or(StringView {}));
    read_outcome(crash, report);
    TRY(read_images(crash, report));
    auto const* threads = report.get_array("threads"_sv);
    JSON::Value const* thread = threads && threads->size() > 0 ? &threads->at(0) : nullptr;
    TRY(read_state(crash, thread ? thread->get_object("threadState"_sv) : nullptr));
    TRY(read_frames(crash, thread));
    if (crash.identifier.is_empty())
        crash.identifier = TRY(String::from_view(crash.process.view()));
    return crash;
}

ErrorOr<String> report_file_name(Crash const& crash)
{
    auto const time = local_time(crash);
    StringBuilder out;
    out.appendff("{}-{}-{:02}-{:02}-{:02}{:02}{:02}.ips", crash.process.view(), time.year, time.month, time.day, time.hour, time.minute, time.second);
    return String::from_view(out.view());
}

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/signal_numbers.h>
#include <LibDebug/CrashReport.h>
#include <LibDebug/DebugInfo.h>

// What the kernel says of a crash, read, and each frame given its file and line. The kernel's report is lines of
// "key value" (Documentation/CrashReports.md).

namespace Debug {

namespace {

// Where a library is, by its own name.
constexpr StringView library_directory = "/usr/lib/"_sv;

// "0x1f" or "31".
Optional<u64> parse_number(StringView text)
{
    if (!text.starts_with("0x"_sv))
        return text.to_number<u64>();
    if (text.length() == 2 || text.length() > 18)
        return {};
    u64 value = 0;
    for (char const c : text.substring_view(2)) {
        u64 digit;
        if (c >= '0' && c <= '9')
            digit = static_cast<u64>(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = static_cast<u64>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = static_cast<u64>(c - 'A' + 10);
        else
            return {};
        value = value * 16 + digit;
    }
    return value;
}

// The first word of `rest`, which is left with what follows it.
StringView take_word(StringView& rest)
{
    auto const space = rest.find(' ');
    if (!space.has_value()) {
        auto const word = rest;
        rest = {};
        return word;
    }
    auto const word = rest.substring_view(0, space.value());
    rest = rest.substring_view(space.value() + 1);
    return word;
}

ErrorOr<u64> number(StringView text)
{
    auto const value = parse_number(text);
    if (!value.has_value())
        return Error::from_string_literal("a crash report's number isn't one");
    return value.value();
}

StringView last_component(StringView path)
{
    auto const slash = path.find_last('/');
    return slash.has_value() ? path.substring_view(slash.value() + 1) : path;
}

ErrorOr<void> read_frame(Crash& crash, StringView rest)
{
    CrashFrame frame;
    frame.address = TRY(number(take_word(rest)));
    auto const image = take_word(rest);
    if (image != "-"_sv)
        frame.image = static_cast<size_t>(TRY(number(image)));
    frame.address_in_file = TRY(number(take_word(rest)));
    frame.symbol_offset = TRY(number(take_word(rest)));
    if (rest != "??"_sv)
        frame.symbol = TRY(String::from_view(rest));
    TRY(crash.frames.try_append(move(frame)));
    return {};
}

// From the root, with no "." or ".." in it: somewhere a file can be looked for and nowhere else.
bool is_plain_path(StringView path)
{
    if (!path.starts_with('/'))
        return false;
    size_t start = 1;
    while (start <= path.length()) {
        auto const slash = path.substring_view(start).find('/');
        size_t const end = slash.has_value() ? start + slash.value() : path.length();
        auto const component = path.substring_view(start, end - start);
        if (component == "."_sv || component == ".."_sv)
            return false;
        start = end + 1;
    }
    return true;
}

ErrorOr<void> read_image(Crash& crash, StringView rest)
{
    auto const index = static_cast<size_t>(TRY(number(take_word(rest))));
    if (index > 64)
        return Error::from_string_literal("a crash report names too many images");
    while (crash.images.size() <= index)
        TRY(crash.images.try_append({}));
    auto& image = crash.images[index];
    image.bias = TRY(number(take_word(rest)));
    image.lowest = TRY(number(take_word(rest)));
    image.highest = TRY(number(take_word(rest)));
    image.name = TRY(String::from_view(last_component(rest)));
    // A library, by its own name, is where libraries are.
    StringBuilder path;
    if (!rest.contains('/'))
        path.append(library_directory);
    path.append(rest);
    // Anything else isn't a file to read: the image is named, and nothing is looked up in it.
    if (is_plain_path(path.view()))
        image.path = TRY(String::from_view(path.view()));
    return {};
}

ErrorOr<void> read_line(Crash& crash, StringView line, bool& saw_process)
{
    auto rest = line;
    auto const key = take_word(rest);
    if (key == "process"_sv) {
        crash.pid = static_cast<i32>(TRY(number(take_word(rest))));
        crash.process = TRY(String::from_view(rest));
        saw_process = true;
    } else if (key == "parent"_sv) {
        crash.parent_pid = static_cast<i32>(TRY(number(rest)));
    } else if (key == "user"_sv) {
        crash.uid = static_cast<u32>(TRY(number(rest)));
    } else if (key == "path"_sv) {
        crash.path = TRY(String::from_view(rest));
    } else if (key == "signal"_sv) {
        crash.signal = static_cast<int>(TRY(number(rest)));
    } else if (key == "code"_sv) {
        auto const code = rest.to_number<int>();
        crash.code = code.value_or(0);
    } else if (key == "exception"_sv) {
        crash.exception = TRY(String::from_view(rest));
    } else if (key == "address"_sv) {
        crash.address = TRY(number(rest));
    } else if (key == "state"_sv) {
        while (!rest.is_empty())
            TRY(crash.state.try_append(TRY(number(take_word(rest)))));
    } else if (key == "extra"_sv) {
        TRY(crash.extra_names.try_append(TRY(String::from_view(take_word(rest)))));
        TRY(crash.extra_values.try_append(TRY(number(rest))));
    } else if (key == "frame"_sv) {
        TRY(read_frame(crash, rest));
    } else if (key == "image"_sv) {
        TRY(read_image(crash, rest));
    }
    // Anything else is something newer than this: passed over.
    return {};
}

// The image's DWARF: in its dSYM, or itself.
struct LoadedDebugInfo {
    Vector<u8> bytes;
    OwnPtr<DebugInfo> info;
};

Optional<LoadedDebugInfo> load_debug_info(CrashImage const& image, FileReader const& read_file)
{
    if (image.path.is_empty())
        return {};
    StringBuilder symbols;
    symbols.appendff("{}.dSYM/Contents/Resources/DWARF/{}", image.path.view(), image.name.view());
    StringView const candidates[] = { symbols.view(), image.path.view() };
    for (auto candidate : candidates) {
        auto bytes = read_file(candidate);
        if (!bytes.has_value())
            continue;
        LoadedDebugInfo loaded;
        loaded.bytes = move(bytes.value());
        auto info = DebugInfo::load(loaded.bytes.span());
        if (info.is_error())
            continue;
        loaded.info = info.release_value();
        return loaded;
    }
    return {};
}

}

ErrorOr<Crash> parse_kernel_report(StringView text)
{
    Crash crash;
    bool saw_process = false;
    size_t start = 0;
    while (start < text.length()) {
        auto const end = text.find('\n', start).value_or(text.length());
        auto const line = text.substring_view(start, end - start);
        start = end + 1;
        if (!line.is_empty())
            TRY(read_line(crash, line, saw_process));
    }
    if (!saw_process)
        return Error::from_string_literal("not a crash report");
    for (auto const& frame : crash.frames) {
        if (frame.image.has_value() && frame.image.value() >= crash.images.size())
            return Error::from_string_literal("a crash report's frame is in an image it doesn't name");
    }
    return crash;
}

void add_source_locations(Crash& crash, FileReader const& read_file)
{
    for (size_t index = 0; index < crash.images.size(); ++index) {
        auto const& image = crash.images[index];
        if (image.path.is_empty())
            continue;
        auto loaded = load_debug_info(image, read_file);
        if (!loaded.has_value())
            continue;
        for (size_t number = 0; number < crash.frames.size(); ++number) {
            auto& frame = crash.frames[number];
            if (!frame.image.has_value() || frame.image.value() != index)
                continue;
            // A return address is after the call: the line's the call's.
            u64 const looked_up = frame.address_in_file - (number == 0 ? 0 : 1);
            if (frame.symbol.is_empty()) {
                if (auto const* function = loaded->info->function_at(looked_up); function) {
                    if (auto name = String::from_view(function->name.view()); !name.is_error()) {
                        frame.symbol = name.release_value();
                        frame.symbol_offset = frame.address_in_file - function->low_pc;
                    }
                }
            }
            auto const location = loaded->info->location_of(looked_up);
            if (!location.has_value() || location->line == 0)
                continue;
            if (auto file = String::from_view(last_component(location->file.view())); !file.is_error()) {
                frame.source_file = file.release_value();
                frame.source_line = location->line;
            }
        }
    }
}

StringView signal_description(int signal)
{
    switch (signal) {
    case SIGHUP:
        return "Hangup"_sv;
    case SIGINT:
        return "Interrupt"_sv;
    case SIGQUIT:
        return "Quit"_sv;
    case SIGILL:
        return "Illegal instruction"_sv;
    case SIGTRAP:
        return "Trace/BPT trap"_sv;
    case SIGABRT:
        return "Abort trap"_sv;
    case SIGFPE:
        return "Floating point exception"_sv;
    case SIGKILL:
        return "Killed"_sv;
    case SIGBUS:
        return "Bus error"_sv;
    case SIGSEGV:
        return "Segmentation fault"_sv;
    case SIGSYS:
        return "Bad system call"_sv;
    default:
        return "Terminated"_sv;
    }
}

StringView exception_type(int signal)
{
    switch (signal) {
    case SIGSEGV:
    case SIGBUS:
        return "EXC_BAD_ACCESS"_sv;
    case SIGILL:
        return "EXC_BAD_INSTRUCTION"_sv;
    case SIGTRAP:
        return "EXC_BREAKPOINT"_sv;
    case SIGFPE:
        return "EXC_ARITHMETIC"_sv;
    default:
        return "EXC_CRASH"_sv;
    }
}

}

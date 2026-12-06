/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/profile.h>
#include <LibDebug/Profile.h>
#include <LibDebug/SampleReport.h>
#include <LibTest/TestCase.h>

// A profile, as /dev/profile says it, read; and what `sample` writes of one, in a Mac's words and columns.
// /usr/tests/profile has the kernel profile a real program.

namespace {

String text(StringView view)
{
    return MUST(String::from_view(view));
}

template<typename Record>
void add_record(Vector<u8>& bytes, Record record, u16 type, u32 thread, u64 time, ReadonlyBytes tail = {})
{
    size_t const size = (sizeof(record) + tail.size() + 7) & ~size_t(7);
    record.record = { type, static_cast<u16>(size), thread, time };
    size_t const at = bytes.size();
    MUST(bytes.try_resize(at + size));
    __builtin_memset(bytes.data() + at, 0, size);
    __builtin_memcpy(bytes.data() + at, &record, sizeof(record));
    if (tail.size())
        __builtin_memcpy(bytes.data() + at + sizeof(record), tail.data(), tail.size());
}

template<typename... Addresses>
Vector<u64> frames(Addresses... addresses)
{
    Vector<u64> made;
    (made.append(static_cast<u64>(addresses)), ...);
    return made;
}

ReadonlyBytes with_zero(StringView view)
{
    return { reinterpret_cast<u8 const*>(view.characters_without_null_termination()), view.length() + 1 };
}

void add_sample(Vector<u8>& bytes, u32 thread, u64 time, Vector<u64> const& frames, bool running)
{
    vulture_profile_sample sample {};
    sample.depth = static_cast<u32>(frames.size());
    sample.flags = running ? PROFILE_SAMPLE_RUNNING : 0;
    add_record(bytes, sample, PROFILE_RECORD_SAMPLE, thread, time, { reinterpret_cast<u8 const*>(frames.data()), frames.size() * sizeof(u64) });
}

// Two threads: the main one, in hot() six times and cold() four, from two places in main(); a worker, in hot() five.
Debug::Profile two_threads()
{
    Debug::Profile profile;
    profile.pid = 42;
    profile.path = text("/Applications/Hello.app/Contents/MacOS/hello"_sv);
    MUST(profile.threads.try_append({ 1, text("hello"_sv) }));
    MUST(profile.threads.try_append({ 2, text("worker"_sv) }));
    auto add = [&](u32 thread, Vector<u64> frames) { MUST(profile.samples.try_append({ thread, 0, true, move(frames) })); };
    for (int i = 0; i < 6; ++i)
        add(1, frames(0x1100, 0x1050, 0x7000));
    for (int i = 0; i < 4; ++i)
        add(1, frames(0x1200, 0x1060, 0x7000));
    for (int i = 0; i < 5; ++i)
        add(2, frames(0x1100, 0x1300, 0x8000));
    return profile;
}

struct Known {
    u64 address;
    bool is_return;
    StringView function;
    u64 offset;
    StringView image;
    StringView file;
    u32 line;
};

constexpr Known known[] = {
    { 0x1100, false, "hot"_sv, 0, "hello"_sv, "hello.cpp"_sv, 3 },
    { 0x1200, false, "cold"_sv, 0, "hello"_sv, {}, 0 },
    { 0x1050, true, "main"_sv, 80, "hello"_sv, "hello.cpp"_sv, 12 },
    { 0x1060, true, "main"_sv, 96, "hello"_sv, "hello.cpp"_sv, 13 },
    { 0x1300, true, "work"_sv, 16, "hello"_sv, {}, 0 },
    { 0x7000, true, "start"_sv, 0, "dyld"_sv, {}, 0 },
};

// What a symbolizer would say of those; of 0x8000, only that it's in libc.so; of anything else, nothing.
class FakeSymbols {
public:
    Debug::ProfileSymbol const& symbolize(u64 address, bool is_return)
    {
        auto symbol = MUST(try_make<Debug::ProfileSymbol>());
        for (auto const& one : known) {
            if (one.address != address || one.is_return != is_return)
                continue;
            symbol->function = text(one.function);
            symbol->offset = one.offset;
            symbol->image = text(one.image);
            symbol->image_path = text(one.image == "dyld"_sv ? "/usr/lib/dyld"_sv : "/Applications/Hello.app/Contents/MacOS/hello"_sv);
            symbol->file = text(one.file);
            symbol->line = one.line;
        }
        if (address == 0x8000) {
            symbol->image = text("libc.so"_sv);
            symbol->image_path = text("/usr/lib/libc.so"_sv);
            symbol->image_start = 0x7f00;
        }
        m_made.append(move(symbol));
        return *m_made.last();
    }

private:
    Vector<OwnPtr<Debug::ProfileSymbol>> m_made;
};

Debug::SampleHeader header()
{
    Debug::SampleHeader header;
    header.process = text("hello"_sv);
    header.pid = 42;
    header.path = text("/Applications/Hello.app/Contents/MacOS/hello"_sv);
    header.load_address = 0x1000;
    header.identifier = text("com.vulture.hello"_sv);
    header.version = text("1.0 (1)"_sv);
    header.code_type = text("ARM64"_sv);
    header.platform = text("vultureOS"_sv);
    header.parent = text("launchd"_sv);
    header.parent_pid = 1;
    header.date_time = text("2026-12-05 13:45:09.123 +0530"_sv);
    header.launch_time = text("2026-12-05 13:40:00.000 +0530"_sv);
    header.os_version = text("vultureOS 1.0 (1A0)"_sv);
    header.footprint_bytes = 32715571;
    header.peak_footprint_bytes = 33 * 1024 * 1024;
    return header;
}

String report()
{
    auto const profile = two_threads();
    FakeSymbols symbols;
    Vector<Debug::SampleImage> images;
    MUST(images.try_append({ 0x1000, 0x3000, text("com.vulture.hello"_sv), text("1.0"_sv), text("/Applications/Hello.app/Contents/MacOS/hello"_sv) }));
    MUST(images.try_append({ 0x7000, 0x7800, text("dyld"_sv), {}, text("/usr/lib/dyld"_sv) }));
    Debug::SampleSymbolizer const symbolize = [&](u64 address, bool is_return) -> Debug::ProfileSymbol const& {
        return symbols.symbolize(address, is_return);
    };
    return MUST(Debug::format_sample_report(header(), profile, images, symbolize));
}

bool contains(StringView text, StringView part)
{
    return text.find(part).has_value();
}

}

TEST_CASE(the_header_is_a_macs)
{
    auto const written = report();
    EXPECT(written.view().starts_with("Analysis of sampling hello (pid 42) every 1 millisecond\n"
                                      "Process:         hello [42]\n"
                                      "Path:            /Applications/Hello.app/Contents/MacOS/hello\n"
                                      "Load Address:    0x1000\n"
                                      "Identifier:      com.vulture.hello\n"
                                      "Version:         1.0 (1)\n"
                                      "Code Type:       ARM64\n"
                                      "Platform:        vultureOS\n"
                                      "Parent Process:  launchd [1]\n"
                                      "Target Type:     live task\n"
                                      "\n"
                                      "Date/Time:       2026-12-05 13:45:09.123 +0530\n"
                                      "Launch Time:     2026-12-05 13:40:00.000 +0530\n"
                                      "OS Version:      vultureOS 1.0 (1A0)\n"
                                      "Report Version:  7\n"
                                      "Analysis Tool:   /usr/bin/sample\n"
                                      "\n"
                                      "Physical footprint:         31.2M\n"
                                      "Physical footprint (peak):  33.0M\n"
                                      "Idle exit:                  untracked\n"
                                      "----\n"
                                      "\n"_sv));
}

TEST_CASE(the_call_graph_branches_where_its_samples_did)
{
    auto const written = report();
    EXPECT(contains(written.view(), "Call graph:\n"
                                    "    10 Thread_1\n"
                                    "    + 10 start  (in dyld) + 0  [0x7000]\n"
                                    "    +   6 main  (in hello) + 80  [0x1050]  hello.cpp:12\n"
                                    "    +   ! 6 hot  (in hello) + 0  [0x1100]  hello.cpp:3\n"
                                    "    +   4 main  (in hello) + 96  [0x1060]  hello.cpp:13\n"
                                    "    +     4 cold  (in hello) + 0  [0x1200]\n"
                                    "    5 Thread_2: worker\n"
                                    "      5 ???  (in libc.so)  load address 0x7f00 + 0x100  [0x8000]\n"
                                    "        5 work  (in hello) + 16  [0x1300]\n"
                                    "          5 hot  (in hello) + 0  [0x1100]  hello.cpp:3\n"
                                    "\n"_sv));
}

TEST_CASE(what_is_in_more_than_one_place_and_what_is_on_top)
{
    auto const written = report();
    EXPECT(contains(written.view(), "Total number in stack (recursive counted multiple, when >=5):\n"
                                    "        11       hot  (in hello) + 0  [0x1100]  hello.cpp:3\n"
                                    "\n"
                                    "Sort by top of stack, same collapsed (when >= 5):\n"
                                    "        hot  (in hello)        11\n"
                                    "\n"_sv));
    // cold() was on top four times: fewer than five.
    EXPECT(!contains(written.view(), "cold  (in hello)        "_sv));
}

TEST_CASE(the_images_end_it)
{
    auto const written = report();
    EXPECT(written.view().ends_with("Binary Images:\n"
                                    "            0x1000 -             0x2fff  com.vulture.hello (1.0) /Applications/Hello.app/Contents/MacOS/hello\n"
                                    "            0x7000 -             0x77ff  dyld (0) /usr/lib/dyld\n"_sv));
}

TEST_CASE(what_is_not_the_systems_is_marked_and_no_version_is_0)
{
    Vector<Debug::SampleImage> images;
    MUST(images.try_append({ 0x400000, 0x401650, text("leaker"_sv), {}, text("/usr/tests/leaker"_sv) }));
    MUST(images.try_append({ 0x7000, 0x7800, text("libSystem.B.dylib"_sv), {}, text("/usr/lib/libSystem.B.dylib"_sv) }));
    StringBuilder out;
    Debug::append_binary_images(out, images);
    EXPECT_EQ(out.view(), "Binary Images:\n"
                          "          0x400000 -           0x40164f +leaker (0) /usr/tests/leaker\n"
                          "            0x7000 -             0x77ff  libSystem.B.dylib (0) /usr/lib/libSystem.B.dylib\n"_sv);

    auto unversioned = header();
    unversioned.version = {};
    StringBuilder header_out;
    Debug::append_process_header(header_out, unversioned, "/usr/bin/leaks"_sv);
    EXPECT(header_out.view().starts_with("Process:         hello [42]\n"_sv));
    EXPECT(contains(header_out.view(), "\nVersion:         0\n"_sv));
    EXPECT(contains(header_out.view(), "\nAnalysis Tool:   /usr/bin/leaks\n"_sv));
    EXPECT(header_out.view().ends_with("Idle exit:                  untracked\n----\n\n"_sv));
}

TEST_CASE(footprints_are_said_as_a_mac_says_them)
{
    EXPECT(MUST(Debug::format_footprint(0)).view() == "0K"_sv);
    EXPECT(MUST(Debug::format_footprint(1536)).view() == "2K"_sv);
    EXPECT(MUST(Debug::format_footprint(32715571)).view() == "31.2M"_sv);
    EXPECT(MUST(Debug::format_footprint(3ull * 1024 * 1024 * 1024 / 2)).view() == "1.5G"_sv);
}

TEST_CASE(the_kernels_records_are_read)
{
    Vector<u8> bytes;
    vulture_profile_process process {};
    process.pid = 42;
    process.parent = 1;
    process.path_length = sizeof("/usr/bin/hello");
    add_record(bytes, process, PROFILE_RECORD_PROCESS, 0, 100, with_zero("/usr/bin/hello"_sv));
    vulture_profile_image image {};
    image.bias = 0x400000;
    image.kind = PROFILE_IMAGE_PROGRAM;
    image.path_length = sizeof("/usr/bin/hello");
    add_record(bytes, image, PROFILE_RECORD_IMAGE, 0, 100, with_zero("/usr/bin/hello"_sv));
    vulture_profile_mapping mapping {};
    mapping.start = 0x70000000;
    mapping.end = 0x70010000;
    mapping.offset = 0x1000;
    mapping.path_length = sizeof("/usr/lib/libc.so");
    add_record(bytes, mapping, PROFILE_RECORD_MAPPING, 0, 100, with_zero("/usr/lib/libc.so"_sv));
    vulture_profile_thread thread {};
    thread.name_length = sizeof("worker");
    add_record(bytes, thread, PROFILE_RECORD_THREAD, 7, 110, with_zero("worker"_sv));
    add_sample(bytes, 7, 120, frames(0x401000, 0x402000), true);
    add_sample(bytes, 7, 130, frames(0x70001000), false);
    vulture_profile_signpost signpost {};
    signpost.id = 9;
    signpost.kind = PROFILE_SIGNPOST_BEGIN;
    signpost.name_length = sizeof("Load");
    add_record(bytes, signpost, PROFILE_RECORD_SIGNPOST, 7, 140, with_zero("Load"_sv));
    vulture_profile_allocation allocation {};
    allocation.address = 0x9000;
    allocation.size = 64;
    allocation.depth = 1;
    u64 const where = 0x401234;
    add_record(bytes, allocation, PROFILE_RECORD_ALLOCATION, 7, 150, { reinterpret_cast<u8 const*>(&where), sizeof(where) });
    vulture_profile_free freed {};
    freed.address = 0x9000;
    add_record(bytes, freed, PROFILE_RECORD_FREE, 7, 160);
    vulture_profile_lost lost {};
    lost.count = 3;
    add_record(bytes, lost, PROFILE_RECORD_LOST, 0, 170);
    vulture_profile_exit exit {};
    exit.status = 0;
    add_record(bytes, exit, PROFILE_RECORD_EXIT, 0, 180);

    Debug::ProfileReader reader;
    EXPECT(!reader.add(bytes.span()).is_error());
    auto const& profile = reader.profile();
    EXPECT_EQ(profile.pid, 42);
    EXPECT_EQ(profile.parent, 1);
    EXPECT(profile.name() == "hello"_sv);
    EXPECT_EQ(profile.images.size(), 2u);
    EXPECT(profile.images[0].bias.has_value() && profile.images[0].bias.value() == 0x400000u);
    EXPECT(!profile.images[1].bias.has_value() && profile.images[1].offset == 0x1000u);
    EXPECT(profile.thread_name(7) == "worker"_sv);
    EXPECT_EQ(profile.samples.size(), 2u);
    EXPECT(profile.samples[0].running && !profile.samples[1].running);
    EXPECT_EQ(profile.samples[0].frames.size(), 2u);
    EXPECT_EQ(profile.samples[0].frames[1], 0x402000u);
    EXPECT_EQ(profile.signposts.size(), 1u);
    EXPECT(profile.signposts[0].name.view() == "Load"_sv);
    EXPECT_EQ(profile.allocations.size(), 1u);
    EXPECT(profile.allocations[0].freed.has_value() && profile.allocations[0].freed.value() == 160u);
    EXPECT_EQ(profile.lost, 3u);
    EXPECT(reader.has_ended());
    EXPECT_EQ(profile.first_time, 100u);
    EXPECT_EQ(profile.last_time, 180u);
}

TEST_CASE(a_record_cut_short_is_an_error)
{
    Vector<u8> bytes;
    vulture_profile_exit exit {};
    add_record(bytes, exit, PROFILE_RECORD_EXIT, 0, 1);
    Debug::ProfileReader reader;
    EXPECT(reader.add(bytes.span().slice(0, bytes.size() - 4)).is_error());
}

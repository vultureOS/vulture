/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/profile.h>
#include <LibBase/OwnPtr.h>
#include <LibDebug/ProfileAnalysis.h>
#include <LibTest/TestCase.h>

// What Profiler shows of a profile: the call tree (top down, by thread, inverted, without the system's code), the
// heaviest stack, the flame graph, signpost intervals, allocation statistics, the tracks, and how it says times and sizes.

namespace {

String text(StringView view)
{
    return MUST(String::from_view(view));
}

template<typename... Addresses>
Vector<u64> frames(Addresses... addresses)
{
    Vector<u64> made;
    (made.append(static_cast<u64>(addresses)), ...);
    return made;
}

// The main thread runs hot() six times and cold() three, both from main(); a worker runs hot() four times, from work();
// and the worker is seen waiting twice, which a time profile doesn't count. 1 ms apart.
Debug::Profile profile()
{
    Debug::Profile made;
    made.pid = 42;
    made.path = text("/usr/bin/hello"_sv);
    MUST(made.threads.try_append({ 7, text("hello"_sv) }));
    MUST(made.threads.try_append({ 9, text("worker"_sv) }));
    u64 time = 0;
    auto add = [&](u32 thread, bool running, Vector<u64> frames) {
        MUST(made.samples.try_append({ thread, time, running, move(frames) }));
        time += 1'000'000;
    };
    for (int i = 0; i < 6; ++i)
        add(7, true, frames(0x1100, 0x1050, 0x7000));
    for (int i = 0; i < 3; ++i)
        add(7, true, frames(0x1200, 0x1060, 0x7000));
    for (int i = 0; i < 4; ++i)
        add(9, true, frames(0x1104, 0x1300, 0x8000));
    for (int i = 0; i < 2; ++i)
        add(9, false, frames(0x8100, 0x1300, 0x8000));
    return made;
}

struct Known {
    u64 address;
    StringView function;
    StringView image;
    StringView path;
};

constexpr Known known[] = {
    { 0x1100, "hot"_sv, "hello"_sv, "/Users/me/hello"_sv },
    { 0x1104, "hot"_sv, "hello"_sv, "/Users/me/hello"_sv },
    { 0x1200, "cold"_sv, "hello"_sv, "/Users/me/hello"_sv },
    { 0x1050, "main"_sv, "hello"_sv, "/Users/me/hello"_sv },
    { 0x1060, "main"_sv, "hello"_sv, "/Users/me/hello"_sv },
    { 0x1300, "work"_sv, "hello"_sv, "/Users/me/hello"_sv },
    { 0x7000, "start"_sv, "dyld"_sv, "/usr/lib/dyld"_sv },
    { 0x8000, "thread_entry"_sv, "libSystem.B.dylib"_sv, "/usr/lib/libSystem.B.dylib"_sv },
};

class FakeSymbols {
public:
    Debug::ProfileSymbol const& symbolize(u64 address)
    {
        auto symbol = MUST(try_make<Debug::ProfileSymbol>());
        for (auto const& one : known) {
            if (one.address != address)
                continue;
            symbol->function = text(one.function);
            symbol->image = text(one.image);
            symbol->image_path = text(one.path);
        }
        m_made.append(move(symbol));
        return *m_made.last();
    }

private:
    Vector<OwnPtr<Debug::ProfileSymbol>> m_made;
};

Debug::CallTree tree_of(Debug::CallTreeOptions options = {})
{
    FakeSymbols symbols;
    Debug::SampleSymbolizer const symbolize = [&](u64 address, bool) -> Debug::ProfileSymbol const& { return symbols.symbolize(address); };
    return MUST(Debug::build_call_tree(profile(), symbolize, options));
}

// Each node of the tree, a line each, indented two spaces a level: "name weight/self".
String outline(Debug::CallTree const& tree)
{
    StringBuilder out;
    Vector<size_t> pending;
    pending.append(0);
    while (!pending.is_empty()) {
        size_t const at = pending.take_last();
        auto const& node = tree.nodes[at];
        for (size_t i = 0; i < node.depth; ++i)
            out.append("  "_sv);
        out.appendff("{} {}/{}\n", node.name.view(), node.weight, node.self_weight);
        for (size_t i = node.children.size(); i > 0; --i)
            pending.append(node.children[i - 1]);
    }
    return MUST(String::from_view(out.view()));
}

}

TEST_CASE(a_time_profile_is_a_tree_of_running_samples_by_thread)
{
    auto const tree = tree_of();
    EXPECT_EQ(outline(tree).view(), "hello (42) 13/0\n"
                                    "  Main Thread  0x7 9/0\n"
                                    "    start 9/0\n"
                                    "      main 9/0\n"
                                    "        hot 6/6\n"
                                    "        cold 3/3\n"
                                    "  worker  0x9 4/0\n"
                                    "    thread_entry 4/0\n"
                                    "      work 4/0\n"
                                    "        hot 4/4\n"_sv);
}

TEST_CASE(inverted_it_starts_from_what_was_running)
{
    auto const tree = tree_of({ .separate_by_thread = false, .invert = true });
    EXPECT_EQ(outline(tree).view(), "hello (42) 13/0\n"
                                    "  hot 10/0\n"
                                    "    main 6/0\n"
                                    "      start 6/6\n"
                                    "    work 4/0\n"
                                    "      thread_entry 4/4\n"
                                    "  cold 3/0\n"
                                    "    main 3/0\n"
                                    "      start 3/3\n"_sv);
}

TEST_CASE(without_the_systems_code)
{
    auto const tree = tree_of({ .separate_by_thread = false, .hide_system_libraries = true });
    EXPECT_EQ(outline(tree).view(), "hello (42) 13/0\n"
                                    "  main 9/0\n"
                                    "    hot 6/6\n"
                                    "    cold 3/3\n"
                                    "  work 4/0\n"
                                    "    hot 4/4\n"_sv);
}

TEST_CASE(the_heaviest_stack_goes_through_a_node)
{
    auto const tree = tree_of();
    // From the process: the main thread's hot(), innermost first.
    auto const stack = Debug::heaviest_stack(tree, 0);
    Vector<StringView> names;
    for (size_t const node : stack)
        names.append(tree.nodes[node].name.view());
    EXPECT_EQ(names.size(), size_t(3));
    EXPECT_EQ(names[0], "hot"_sv);
    EXPECT_EQ(names[1], "main"_sv);
    EXPECT_EQ(names[2], "start"_sv);
    // From the worker's work(): its hot(), and what called it.
    size_t const worker = tree.nodes[0].children[1];
    size_t const work = tree.nodes[tree.nodes[worker].children[0]].children[0];
    auto const through_work = Debug::heaviest_stack(tree, work);
    EXPECT_EQ(through_work.size(), size_t(3));
    EXPECT_EQ(tree.nodes[through_work[0]].name.view(), "hot"_sv);
    EXPECT_EQ(tree.nodes[through_work[2]].name.view(), "thread_entry"_sv);
}

TEST_CASE(a_flame_graph_is_boxes_as_wide_as_their_weight)
{
    auto const tree = tree_of();
    size_t const main_thread = tree.nodes[0].children[0];
    auto const boxes = MUST(Debug::flame_graph(tree, main_thread));
    // The thread, start, main, then hot and cold side by side.
    EXPECT_EQ(boxes.size(), size_t(5));
    EXPECT_EQ(boxes[0].depth, size_t(0));
    EXPECT_EQ(boxes[3].depth, size_t(3));
    EXPECT_EQ(tree.nodes[boxes[3].node].name.view(), "hot"_sv);
    EXPECT(boxes[3].start == 0 && boxes[3].width > 0.66 && boxes[3].width < 0.67);
    EXPECT_EQ(tree.nodes[boxes[4].node].name.view(), "cold"_sv);
    EXPECT(boxes[4].start > 0.66 && boxes[4].width > 0.33 && boxes[4].width < 0.34);
}

TEST_CASE(signposts_pair_up_into_intervals)
{
    Debug::Profile with_signposts;
    auto add = [&](u64 time, u32 kind, u64 id, StringView name) {
        MUST(with_signposts.signposts.try_append({ 1, time, kind, id, text(name) }));
    };
    add(100, PROFILE_SIGNPOST_BEGIN, 1, "Work"_sv);
    add(150, PROFILE_SIGNPOST_EVENT, 0, "Start"_sv);
    add(200, PROFILE_SIGNPOST_BEGIN, 2, "Work"_sv);
    add(300, PROFILE_SIGNPOST_END, 1, "Work"_sv);
    add(400, PROFILE_SIGNPOST_BEGIN, 3, "Load"_sv);
    auto const intervals = MUST(Debug::signpost_intervals(with_signposts));
    EXPECT_EQ(intervals.size(), size_t(4));
    EXPECT(intervals[0].name.view() == "Work"_sv && intervals[0].start == 100 && intervals[0].end.value_or(0) == 300);
    EXPECT(intervals[1].is_event && intervals[1].end.value_or(0) == 150);
    EXPECT(intervals[2].id == 2 && !intervals[2].end.has_value());
    EXPECT(intervals[3].name.view() == "Load"_sv && !intervals[3].end.has_value());
}

TEST_CASE(allocations_are_counted_by_size_the_most_held_first)
{
    Debug::Profile with_allocations;
    auto add = [&](u64 time, u64 size, Optional<u64> freed) {
        MUST(with_allocations.allocations.try_append({ 1, time, 0x1000 + time, size, freed, {} }));
    };
    add(1, 48, {});
    add(2, 40, 5);
    add(3, 2000, {});
    add(4, 100, 6);
    auto const rows = MUST(Debug::allocation_statistics(with_allocations));
    EXPECT_EQ(rows.size(), size_t(4));
    EXPECT_EQ(rows[0].category.view(), "All Heap Allocations"_sv);
    EXPECT(rows[0].persistent == 2 && rows[0].transient == 2 && rows[0].persistent_bytes == 2048 && rows[0].total_bytes == 2188);
    EXPECT_EQ(rows[1].category.view(), "Malloc 1.95 KiB"_sv);
    EXPECT_EQ(rows[2].category.view(), "Malloc 48 Bytes"_sv);
    EXPECT(rows[2].persistent == 1 && rows[2].transient == 1 && rows[2].total == 2);
    EXPECT_EQ(rows[3].category.view(), "Malloc 112 Bytes"_sv);

    auto const held = Debug::bytes_held(with_allocations, 0, 8, 4);
    EXPECT_EQ(held.size(), size_t(4));
    EXPECT_EQ(held[0], u64(88));
    EXPECT_EQ(held[1], u64(2188));
    EXPECT_EQ(held[2], u64(2048));
    EXPECT_EQ(held[3], u64(2048));
}

TEST_CASE(the_processor_track_is_a_share_of_one_processor)
{
    auto const usage = Debug::processor_usage(profile(), 0, 15'000'000, 3, 1'000'000);
    EXPECT_EQ(usage.size(), size_t(3));
    // Five running samples of a millisecond in each of the first two 5 ms; three in the last (two were waiting).
    EXPECT(usage[0] > 0.99f && usage[0] < 1.01f);
    EXPECT(usage[2] > 0.59f && usage[2] < 0.61f);
}

TEST_CASE(times_and_sizes_are_said_as_instruments_says_them)
{
    EXPECT_EQ(MUST(Debug::format_weight(2'000'000'000)).view(), "2.00 s"_sv);
    EXPECT_EQ(MUST(Debug::format_weight(987'000'000)).view(), "987.00 ms"_sv);
    EXPECT_EQ(MUST(Debug::format_weight(1'000'000)).view(), "1.00 ms"_sv);
    EXPECT_EQ(MUST(Debug::format_weight(250'000)).view(), "250.00 \xC2\xB5s"_sv);
    EXPECT_EQ(MUST(Debug::format_percent(987, 1000)).view(), "98.7%"_sv);
    EXPECT_EQ(MUST(Debug::format_percent(1, 3)).view(), "33.3%"_sv);
    EXPECT_EQ(MUST(Debug::format_allocation_bytes(112)).view(), "112 Bytes"_sv);
    EXPECT_EQ(MUST(Debug::format_allocation_bytes(1280)).view(), "1.25 KiB"_sv);
    EXPECT_EQ(MUST(Debug::format_allocation_bytes(2 * 1024 * 1024)).view(), "2.00 MiB"_sv);
    EXPECT_EQ(MUST(Debug::format_recording_time(1'250'000'000)).view(), "00:01.250"_sv);
    EXPECT_EQ(MUST(Debug::format_recording_time(61'000'000'000)).view(), "01:01.000"_sv);
}

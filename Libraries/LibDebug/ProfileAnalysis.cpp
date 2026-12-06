/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/profile.h>
#include <LibBase/QuickSort.h>
#include <LibDebug/ProfileAnalysis.h>

namespace Debug {

namespace {

constexpr u64 nanoseconds_per_microsecond = 1000;
constexpr u64 nanoseconds_per_millisecond = 1000 * nanoseconds_per_microsecond;
constexpr u64 nanoseconds_per_second = 1000 * nanoseconds_per_millisecond;
constexpr u64 kibibyte = 1024;
// What a Mac's malloc rounds a small block up to: Allocations' categories go by it.
constexpr u64 malloc_quantum = 16;

class TreeBuilder {
public:
    TreeBuilder(Profile const& profile, SampleSymbolizer const& symbolize, CallTreeOptions options)
        : m_profile(profile)
        , m_symbolize(symbolize)
        , m_options(options)
    {
    }

    ErrorOr<CallTree> build()
    {
        StringBuilder name;
        name.appendff("{} ({})", m_profile.name(), m_profile.pid);
        TRY(add_node(CallTreeNode::Kind::Process, TRY(String::from_view(name.view())), {}));
        u32 const main_thread = first_thread();
        for (auto const& sample : m_profile.samples) {
            if (!sample.running || sample.frames.is_empty())
                continue;
            size_t at = 0;
            ++m_tree.nodes[at].weight;
            if (m_options.separate_by_thread) {
                at = TRY(thread_node(sample.thread, sample.thread == main_thread));
                ++m_tree.nodes[at].weight;
            }
            for (size_t i = 0; i < sample.frames.size(); ++i) {
                // Top down, from where the thread began; inverted, from what was running.
                size_t const index = m_options.invert ? i : sample.frames.size() - 1 - i;
                auto const& symbol = m_symbolize(sample.frames[index], index != 0);
                if (m_options.hide_system_libraries && is_system_image(symbol.image_path.view()))
                    continue;
                at = TRY(function_node(at, sample.frames[index], symbol));
                ++m_tree.nodes[at].weight;
            }
            ++m_tree.nodes[at].self_weight;
        }
        sort_children();
        return move(m_tree);
    }

private:
    // The process's first thread: its main one.
    [[nodiscard]] u32 first_thread() const
    {
        Optional<u32> first;
        for (auto const& sample : m_profile.samples) {
            if (!first.has_value() || sample.thread < first.value())
                first = sample.thread;
        }
        return first.value_or(0);
    }

    ErrorOr<size_t> add_node(CallTreeNode::Kind kind, String name, Optional<size_t> parent)
    {
        CallTreeNode node;
        node.kind = kind;
        node.name = move(name);
        node.parent = parent;
        if (parent.has_value())
            node.depth = m_tree.nodes[parent.value()].depth + 1;
        TRY(m_tree.nodes.try_append(move(node)));
        size_t const index = m_tree.nodes.size() - 1;
        if (parent.has_value())
            TRY(m_tree.nodes[parent.value()].children.try_append(index));
        return index;
    }

    ErrorOr<size_t> thread_node(u32 thread, bool is_main)
    {
        if (auto const* found = m_threads.get(thread))
            return *found;
        StringBuilder name;
        auto const given = m_profile.thread_name(thread);
        name.appendff("{}  {:#x}", is_main ? "Main Thread"_sv : given.is_empty() ? "Thread"_sv : given, thread);
        size_t const index = TRY(add_node(CallTreeNode::Kind::Thread, TRY(String::from_view(name.view())), 0));
        TRY(m_threads.try_set(thread, index));
        return index;
    }

    // A function is one node however many of its addresses were seen; one with no name, an address of its own.
    ErrorOr<size_t> function_node(size_t parent, u64 address, ProfileSymbol const& symbol)
    {
        StringBuilder name;
        if (symbol.function.is_empty())
            name.appendff("{:#x}", address);
        else
            name.append(symbol.function.view());
        for (size_t const child : m_tree.nodes[parent].children) {
            auto const& node = m_tree.nodes[child];
            if (node.name.view() == name.view() && node.image.view() == symbol.image.view())
                return child;
        }
        size_t const index = TRY(add_node(CallTreeNode::Kind::Function, TRY(String::from_view(name.view())), parent));
        auto& node = m_tree.nodes[index];
        node.image = TRY(String::from_view(symbol.image.view()));
        node.image_path = TRY(String::from_view(symbol.image_path.view()));
        node.file = TRY(String::from_view(symbol.file.view()));
        node.line = symbol.line;
        node.address = address;
        return index;
    }

    void sort_children()
    {
        auto& nodes = m_tree.nodes;
        for (auto& node : nodes) {
            quick_sort(node.children.span(), [&nodes](size_t a, size_t b) {
                if (nodes[a].weight != nodes[b].weight)
                    return nodes[a].weight > nodes[b].weight;
                return nodes[a].name.view() < nodes[b].name.view();
            });
        }
    }

    Profile const& m_profile;
    SampleSymbolizer const& m_symbolize;
    CallTreeOptions m_options;
    CallTree m_tree;
    HashMap<u32, size_t> m_threads;
};

// "1.25" of `unit`: to two places, rounded.
void append_hundredths(StringBuilder& out, u64 value, u64 unit)
{
    u64 const hundredths = (value * 100 + unit / 2) / unit;
    out.appendff("{}.{:02}", hundredths / 100, hundredths % 100);
}

}

ErrorOr<CallTree> build_call_tree(Profile const& profile, SampleSymbolizer const& symbolize, CallTreeOptions options)
{
    TreeBuilder builder(profile, symbolize, options);
    return builder.build();
}

Vector<size_t> heaviest_stack(CallTree const& tree, size_t node)
{
    Vector<size_t> stack;
    if (node >= tree.nodes.size())
        return stack;
    size_t leaf = node;
    while (!tree.nodes[leaf].children.is_empty())
        leaf = tree.nodes[leaf].children.first();
    for (Optional<size_t> at = leaf; at.has_value(); at = tree.nodes[at.value()].parent) {
        if (tree.nodes[at.value()].kind != CallTreeNode::Kind::Function)
            break;
        stack.append(at.value());
    }
    return stack;
}

ErrorOr<Vector<FlameBox>> flame_graph(CallTree const& tree, size_t root)
{
    Vector<FlameBox> boxes;
    if (root >= tree.nodes.size() || tree.nodes[root].weight == 0)
        return boxes;
    double const whole = static_cast<double>(tree.nodes[root].weight);
    Vector<FlameBox> pending;
    TRY(pending.try_append({ root, 0, 0, 1 }));
    while (!pending.is_empty()) {
        auto const box = pending.take_last();
        TRY(boxes.try_append(box));
        double start = box.start;
        for (size_t const child : tree.nodes[box.node].children) {
            double const width = static_cast<double>(tree.nodes[child].weight) / whole;
            TRY(pending.try_append({ child, box.depth + 1, start, width }));
            start += width;
        }
    }
    quick_sort(boxes.span(), [](FlameBox const& a, FlameBox const& b) {
        return a.depth != b.depth ? a.depth < b.depth : a.start < b.start;
    });
    return boxes;
}

ErrorOr<Vector<SignpostInterval>> signpost_intervals(Profile const& profile)
{
    Vector<SignpostInterval> intervals;
    for (auto const& signpost : profile.signposts) {
        if (signpost.kind == PROFILE_SIGNPOST_END) {
            // The latest of its begins that hasn't ended.
            for (size_t i = intervals.size(); i > 0; --i) {
                auto& interval = intervals[i - 1];
                if (!interval.is_event && !interval.end.has_value() && interval.id == signpost.id
                    && interval.name.view() == signpost.name.view()) {
                    interval.end = signpost.time;
                    break;
                }
            }
            continue;
        }
        SignpostInterval interval;
        interval.name = TRY(String::from_view(signpost.name.view()));
        interval.id = signpost.id;
        interval.thread = signpost.thread;
        interval.start = signpost.time;
        interval.is_event = signpost.kind == PROFILE_SIGNPOST_EVENT;
        if (interval.is_event)
            interval.end = signpost.time;
        TRY(intervals.try_append(move(interval)));
    }
    quick_sort(intervals.span(), [](SignpostInterval const& a, SignpostInterval const& b) { return a.start < b.start; });
    return intervals;
}

ErrorOr<Vector<AllocationStatistics>> allocation_statistics(Profile const& profile)
{
    Vector<AllocationStatistics> rows;
    TRY(rows.try_append({ TRY(String::from_view("All Heap Allocations"_sv)), 0, 0, 0, 0, 0 }));
    HashMap<u64, size_t> by_size;
    for (auto const& allocation : profile.allocations) {
        u64 const size = (allocation.size + malloc_quantum - 1) / malloc_quantum * malloc_quantum;
        size_t row = 0;
        if (auto const* found = by_size.get(size)) {
            row = *found;
        } else {
            StringBuilder category;
            category.appendff("Malloc {}", TRY(format_allocation_bytes(size)).view());
            TRY(rows.try_append({ TRY(String::from_view(category.view())), 0, 0, 0, 0, 0 }));
            row = rows.size() - 1;
            TRY(by_size.try_set(size, row));
        }
        size_t const counted_in[] = { 0, row };
        for (size_t const index : counted_in) {
            auto& statistics = rows[index];
            ++statistics.total;
            statistics.total_bytes += allocation.size;
            if (allocation.freed.has_value()) {
                ++statistics.transient;
            } else {
                ++statistics.persistent;
                statistics.persistent_bytes += allocation.size;
            }
        }
    }
    quick_sort(rows.span().slice(1), [](AllocationStatistics const& a, AllocationStatistics const& b) {
        if (a.persistent_bytes != b.persistent_bytes)
            return a.persistent_bytes > b.persistent_bytes;
        if (a.total_bytes != b.total_bytes)
            return a.total_bytes > b.total_bytes;
        return a.category.view() < b.category.view();
    });
    return rows;
}

Vector<float> processor_usage(Profile const& profile, u64 start, u64 end, size_t buckets, u64 interval)
{
    Vector<float> usage;
    if (buckets == 0 || end <= start)
        return usage;
    MUST(usage.try_resize(buckets));
    u64 const span = end - start;
    for (auto const& sample : profile.samples) {
        if (!sample.running || sample.time < start || sample.time >= end)
            continue;
        size_t const bucket = static_cast<size_t>((sample.time - start) * buckets / span);
        usage[bucket] += static_cast<float>(interval);
    }
    float const bucket_time = static_cast<float>(span) / static_cast<float>(buckets);
    for (auto& share : usage)
        share /= bucket_time;
    return usage;
}

Vector<u64> bytes_held(Profile const& profile, u64 start, u64 end, size_t buckets)
{
    Vector<u64> held;
    if (buckets == 0 || end <= start)
        return held;
    MUST(held.try_resize(buckets));
    u64 const span = end - start;
    for (size_t bucket = 0; bucket < buckets; ++bucket) {
        u64 const at = start + span * (bucket + 1) / buckets;
        for (auto const& allocation : profile.allocations) {
            if (allocation.time <= at && (!allocation.freed.has_value() || allocation.freed.value() > at))
                held[bucket] += allocation.size;
        }
    }
    return held;
}

ErrorOr<String> format_weight(u64 nanoseconds)
{
    StringBuilder out;
    if (nanoseconds >= nanoseconds_per_second) {
        append_hundredths(out, nanoseconds, nanoseconds_per_second);
        out.append(" s"_sv);
    } else if (nanoseconds >= nanoseconds_per_millisecond) {
        append_hundredths(out, nanoseconds, nanoseconds_per_millisecond);
        out.append(" ms"_sv);
    } else if (nanoseconds >= nanoseconds_per_microsecond) {
        append_hundredths(out, nanoseconds, nanoseconds_per_microsecond);
        out.append(" \xC2\xB5s"_sv);
    } else {
        out.appendff("{} ns", nanoseconds);
    }
    return String::from_view(out.view());
}

ErrorOr<String> format_percent(u64 part, u64 whole)
{
    StringBuilder out;
    u64 const tenths = whole ? (part * 1000 + whole / 2) / whole : 0;
    out.appendff("{}.{}%", tenths / 10, tenths % 10);
    return String::from_view(out.view());
}

ErrorOr<String> format_allocation_bytes(u64 bytes)
{
    StringBuilder out;
    if (bytes < kibibyte) {
        out.appendff("{} Bytes", bytes);
        return String::from_view(out.view());
    }
    u64 unit = kibibyte;
    StringView suffix = " KiB"_sv;
    if (bytes >= kibibyte * kibibyte * kibibyte) {
        unit = kibibyte * kibibyte * kibibyte;
        suffix = " GiB"_sv;
    } else if (bytes >= kibibyte * kibibyte) {
        unit = kibibyte * kibibyte;
        suffix = " MiB"_sv;
    }
    append_hundredths(out, bytes, unit);
    out.append(suffix);
    return String::from_view(out.view());
}

ErrorOr<String> format_recording_time(u64 nanoseconds)
{
    u64 const milliseconds = nanoseconds / nanoseconds_per_millisecond;
    u64 const seconds = milliseconds / 1000;
    StringBuilder out;
    if (seconds >= 3600)
        out.appendff("{:02}:", seconds / 3600);
    out.appendff("{:02}:{:02}.{:03}", (seconds / 60) % 60, seconds % 60, milliseconds % 1000);
    return String::from_view(out.view());
}

}

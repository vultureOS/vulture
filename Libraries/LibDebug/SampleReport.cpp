/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibBase/HashMap.h>
#include <LibBase/OwnPtr.h>
#include <LibBase/QuickSort.h>
#include <LibDebug/SampleReport.h>

namespace Debug {

namespace {

// The second two sections list only what has at least this many.
constexpr u64 shown_from = 5;
// Down a call graph's columns: where a branch has more below it. The first on a line is '+', the next '!', and so on.
constexpr char column_markers[] = { '+', '!', ':', '|' };

// An address in a call graph: the program counter (the innermost frame) or a return address.
struct Frame {
    u64 address { 0 };
    bool is_return { false };

    [[nodiscard]] u64 key() const { return (address << 1) | (is_return ? 1 : 0); }
};

struct Node {
    Frame frame;
    u64 count { 0 };
    Vector<OwnPtr<Node>> children;
};

struct ThreadGraph {
    u32 id { 0 };
    Node root;
};

// How often a frame was in a stack, and in how many places in the graphs.
struct Seen {
    Frame frame;
    u64 total { 0 };
    u64 places { 0 };
};

struct Collapsed {
    String name;
    u64 count { 0 };
};

class Builder {
public:
    Builder(Profile const& profile, SampleSymbolizer const& symbolize, SampleReportOptions options)
        : m_profile(profile)
        , m_symbolize(symbolize)
        , m_options(options)
    {
    }

    ErrorOr<void> add_samples();
    void append_call_graph(StringBuilder&);
    ErrorOr<void> append_in_stack(StringBuilder&);
    ErrorOr<void> append_top_of_stack(StringBuilder&);

private:
    ThreadGraph& graph_for(u32 thread);
    void append_symbol(StringBuilder&, Frame);
    void append_children(StringBuilder&, Node const&, Vector<bool>& columns);
    void count_places(Node const&);

    Profile const& m_profile;
    SampleSymbolizer const& m_symbolize;
    SampleReportOptions m_options;
    Vector<OwnPtr<ThreadGraph>> m_threads;
    HashMap<u64, Seen> m_seen;
    Vector<Collapsed> m_tops;
};

Node& child_of(Node& parent, Frame frame)
{
    for (auto& child : parent.children) {
        if (child->frame.key() == frame.key())
            return *child;
    }
    auto made = MUST(try_make<Node>());
    made->frame = frame;
    parent.children.append(move(made));
    return *parent.children.last();
}

void sort_by_count(Node& node)
{
    quick_sort(node.children.span(), [](OwnPtr<Node> const& a, OwnPtr<Node> const& b) {
        if (a->count != b->count)
            return a->count > b->count;
        return a->frame.address < b->frame.address;
    });
    for (auto& child : node.children)
        sort_by_count(*child);
}

ThreadGraph& Builder::graph_for(u32 thread)
{
    for (auto& graph : m_threads) {
        if (graph->id == thread)
            return *graph;
    }
    auto made = MUST(try_make<ThreadGraph>());
    made->id = thread;
    m_threads.append(move(made));
    return *m_threads.last();
}

ErrorOr<void> Builder::add_samples()
{
    for (auto const& sample : m_profile.samples) {
        if (sample.frames.is_empty())
            continue;
        auto& graph = graph_for(sample.thread);
        ++graph.root.count;
        Node* node = &graph.root;
        // From the outermost in: the last frame is where the thread began.
        for (size_t i = sample.frames.size(); i > 0; --i) {
            Frame const frame { sample.frames[i - 1], i - 1 != 0 };
            node = &child_of(*node, frame);
            ++node->count;
            if (auto* seen = m_seen.get(frame.key()))
                ++seen->total;
            else
                m_seen.set(frame.key(), { frame, 1, 0 });
        }
        // What it was doing: its function, the same wherever in it.
        auto const& symbol = m_symbolize(sample.frames[0], false);
        StringBuilder name;
        if (symbol.function.is_empty())
            append_symbol(name, { sample.frames[0], false });
        else
            name.appendff("{}  (in {})", symbol.function.view(), m_options.full_paths ? symbol.image_path.view() : symbol.image.view());
        bool found = false;
        for (auto& collapsed : m_tops) {
            if (collapsed.name.view() == name.view()) {
                ++collapsed.count;
                found = true;
                break;
            }
        }
        if (!found)
            TRY(m_tops.try_append({ TRY(String::from_view(name.view())), 1 }));
    }
    quick_sort(m_threads.span(), [](OwnPtr<ThreadGraph> const& a, OwnPtr<ThreadGraph> const& b) { return a->id < b->id; });
    for (auto& graph : m_threads) {
        sort_by_count(graph->root);
        count_places(graph->root);
    }
    return {};
}

void Builder::count_places(Node const& node)
{
    for (auto const& child : node.children) {
        if (auto* seen = m_seen.get(child->frame.key()))
            ++seen->places;
        count_places(*child);
    }
}

// "main  (in Hello) + 52  [0x102a6c3c4]  main.cpp:12".
void Builder::append_symbol(StringBuilder& out, Frame frame)
{
    auto const& symbol = m_symbolize(frame.address, frame.is_return);
    auto const image = m_options.full_paths ? symbol.image_path.view() : symbol.image.view();
    if (!symbol.function.is_empty()) {
        out.appendff("{}  (in {}) + {}  [{:#x}]", symbol.function.view(), image, symbol.offset, frame.address);
        if (symbol.line)
            out.appendff("  {}:{}", symbol.file.view(), symbol.line);
        return;
    }
    if (!image.is_empty()) {
        out.appendff("???  (in {})  load address {:#x} + {:#x}  [{:#x}]", image, symbol.image_start, frame.address - symbol.image_start,
            frame.address);
        return;
    }
    out.appendff("???  (in <unknown binary>)  [{:#x}]", frame.address);
}

// Each column says whether that ancestor has more after it, so the eye can follow a branch down.
void Builder::append_children(StringBuilder& out, Node const& parent, Vector<bool>& columns)
{
    for (size_t i = 0; i < parent.children.size(); ++i) {
        auto const& child = *parent.children[i];
        out.append("    "_sv);
        size_t markers = 0;
        for (bool const more : columns) {
            if (more) {
                out.append(column_markers[markers++ % array_size(column_markers)]);
                out.append(' ');
            } else {
                out.append("  "_sv);
            }
        }
        out.appendff("{} ", child.count);
        append_symbol(out, child.frame);
        out.append('\n');
        columns.append(i + 1 < parent.children.size());
        append_children(out, child, columns);
        columns.take_last();
    }
}

void Builder::append_call_graph(StringBuilder& out)
{
    out.append("Call graph:\n"_sv);
    for (size_t i = 0; i < m_threads.size(); ++i) {
        auto const& graph = *m_threads[i];
        out.appendff("    {} Thread_{}", graph.root.count, graph.id);
        auto const name = m_profile.thread_name(graph.id);
        if (!name.is_empty() && name != m_profile.name())
            out.appendff(": {}", name);
        out.append('\n');
        Vector<bool> columns;
        columns.append(i + 1 < m_threads.size());
        append_children(out, graph.root, columns);
    }
    out.append('\n');
}

ErrorOr<void> Builder::append_in_stack(StringBuilder& out)
{
    out.append("Total number in stack (recursive counted multiple, when >=5):\n"_sv);
    Vector<Seen> shown;
    m_seen.for_each([&](u64, Seen const& seen) {
        if (seen.places > 1 && seen.total >= shown_from)
            shown.append(seen);
    });
    quick_sort(shown.span(), [](Seen const& a, Seen const& b) {
        if (a.total != b.total)
            return a.total > b.total;
        return a.frame.address < b.frame.address;
    });
    for (auto const& seen : shown) {
        out.appendff("        {}       ", seen.total);
        append_symbol(out, seen.frame);
        out.append('\n');
    }
    out.append('\n');
    return {};
}

ErrorOr<void> Builder::append_top_of_stack(StringBuilder& out)
{
    out.append("Sort by top of stack, same collapsed (when >= 5):\n"_sv);
    quick_sort(m_tops.span(), [](Collapsed const& a, Collapsed const& b) {
        if (a.count != b.count)
            return a.count > b.count;
        return a.name.view() < b.name.view();
    });
    for (auto const& top : m_tops) {
        if (top.count >= shown_from)
            out.appendff("        {}        {}\n", top.name.view(), top.count);
    }
    out.append('\n');
    return {};
}

void append_field(StringBuilder& out, StringView name, StringView value)
{
    out.appendff("{:<17}{}\n", name, value);
}

void append_footprint_field(StringBuilder& out, StringView name, u64 bytes)
{
    out.appendff("{:<28}{}\n", name, MUST(format_footprint(bytes)).view());
}

}

ErrorOr<String> format_footprint(u64 bytes)
{
    constexpr u64 kilobyte = 1024;
    constexpr u64 megabyte = kilobyte * 1024;
    constexpr u64 gigabyte = megabyte * 1024;
    StringBuilder out;
    if (bytes >= gigabyte) {
        u64 const tenths = (bytes * 10 + gigabyte / 2) / gigabyte;
        out.appendff("{}.{}G", tenths / 10, tenths % 10);
    } else if (bytes >= megabyte) {
        u64 const tenths = (bytes * 10 + megabyte / 2) / megabyte;
        out.appendff("{}.{}M", tenths / 10, tenths % 10);
    } else {
        out.appendff("{}K", (bytes + kilobyte / 2) / kilobyte);
    }
    return String::from_view(out.view());
}

ErrorOr<String> format_sample_report(SampleHeader const& header, Profile const& profile, Vector<SampleImage> const& images,
    SampleSymbolizer const& symbolize, SampleReportOptions options)
{
    Builder builder(profile, symbolize, options);
    TRY(builder.add_samples());
    StringBuilder out;
    out.appendff("Analysis of sampling {} (pid {}) every {} millisecond{}\n", header.process.view(), header.pid, header.interval_milliseconds,
        header.interval_milliseconds == 1 ? ""_sv : "s"_sv);
    append_process_header(out, header, "/usr/bin/sample"_sv);
    builder.append_call_graph(out);
    TRY(builder.append_in_stack(out));
    TRY(builder.append_top_of_stack(out));
    append_binary_images(out, images);
    return String::from_view(out.view());
}

void append_process_header(StringBuilder& out, SampleHeader const& header, StringView analysis_tool)
{
    StringBuilder line;
    line.appendff("{} [{}]", header.process.view(), header.pid);
    append_field(out, "Process:"_sv, line.view());
    append_field(out, "Path:"_sv, header.path.view());
    StringBuilder load;
    load.appendff("{:#x}", header.load_address);
    append_field(out, "Load Address:"_sv, load.view());
    append_field(out, "Identifier:"_sv, header.identifier.view());
    append_field(out, "Version:"_sv, header.version.is_empty() ? "0"_sv : header.version.view());
    append_field(out, "Code Type:"_sv, header.code_type.view());
    append_field(out, "Platform:"_sv, header.platform.view());
    StringBuilder parent;
    parent.appendff("{} [{}]", header.parent.is_empty() ? "???"_sv : header.parent.view(), header.parent_pid);
    append_field(out, "Parent Process:"_sv, parent.view());
    append_field(out, "Target Type:"_sv, "live task"_sv);
    out.append('\n');
    append_field(out, "Date/Time:"_sv, header.date_time.view());
    append_field(out, "Launch Time:"_sv, header.launch_time.view());
    append_field(out, "OS Version:"_sv, header.os_version.view());
    append_field(out, "Report Version:"_sv, "7"_sv);
    append_field(out, "Analysis Tool:"_sv, analysis_tool);
    out.append('\n');
    append_footprint_field(out, "Physical footprint:"_sv, header.footprint_bytes);
    append_footprint_field(out, "Physical footprint (peak):"_sv, header.peak_footprint_bytes);
    out.appendff("{:<28}{}\n", "Idle exit:"_sv, "untracked"_sv);
    out.append("----\n\n"_sv);
}

bool is_system_image(StringView path)
{
    static constexpr StringView system_directories[] = { "/System/"_sv, "/usr/lib/"_sv, "/usr/bin/"_sv, "/usr/sbin/"_sv,
        "/usr/libexec/"_sv, "/bin/"_sv, "/sbin/"_sv, "/Applications/"_sv };
    for (auto const directory : system_directories) {
        if (path.starts_with(directory))
            return true;
    }
    return false;
}

void append_binary_images(StringBuilder& out, Vector<SampleImage> const& images)
{
    out.append("Binary Images:\n"_sv);
    for (auto const& image : images) {
        u64 const last = image.end > image.start ? image.end - 1 : image.start;
        out.appendff("{:#18x} - {:#18x} {}{} ({}) {}\n", image.start, last, is_system_image(image.path.view()) ? ' ' : '+',
            image.name.view(), image.version.is_empty() ? "0"_sv : image.version.view(), image.path.view());
    }
}

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibBase/QuickSort.h>
#include <LibDebug/Leaks.h>

// The trees as a Mac's leaks writes them (measured on macOS 26): a node's line is indented 4 spaces and 3 more for each
// level down; under "<< TOTAL >>", which heads a set of more than one tree, 2 more. A tree of more than one block has a
// blank line after it, and before it unless it's first. With stacks, the trees are in sets by where their first block
// was asked for, each under that stack, outermost frame first.

namespace Debug {

namespace {

constexpr size_t top_indent = 4;
constexpr size_t level_indent = 3;
constexpr size_t under_total_indent = 2;
constexpr u64 kilobyte = 1024;

class LeaksWriter {
public:
    LeaksWriter(Vector<HeapBlock> const& blocks, LeakReport const& report, LeaksFormatOptions const& options)
        : m_blocks(blocks)
        , m_report(report)
        , m_options(options)
    {
    }

    void write_counts(i32 pid)
    {
        u64 const kilobytes = (m_report.bytes_in_use + kilobyte - 1) / kilobyte;
        m_out.appendff("Process {}: {} node{} malloced for {} KB\n", pid, m_report.blocks_in_use, m_report.blocks_in_use == 1 ? ""_sv : "s"_sv,
            kilobytes);
        m_out.appendff("Process {}: {} leak{} for {} total leaked bytes.\n\n", pid, m_report.leaked_blocks,
            m_report.leaked_blocks == 1 ? ""_sv : "s"_sv, m_report.leaked_bytes);
    }

    ErrorOr<void> write_trees()
    {
        if (!m_options.stacks || !m_options.symbolize) {
            TRY(write_set(m_report.roots));
            end_with_blank_line();
            return {};
        }
        auto const groups = TRY(group_by_stack());
        for (auto const& group : groups) {
            if (group.frames)
                TRY(write_stack(group));
            TRY(write_set(group.roots));
            end_with_blank_line();
        }
        return {};
    }

    [[nodiscard]] StringView view() const { return m_out.view(); }

private:
    struct Group {
        bool is_cycle { false };
        Vector<u64> const* frames { nullptr };
        Vector<size_t> roots;
        u64 bytes { 0 };
        size_t first_seen { 0 };
    };

    [[nodiscard]] Vector<u64> const* stack_of(size_t block) const
    {
        if (!m_options.stacks)
            return nullptr;
        auto const* frames = m_options.stacks->get(m_blocks[block].address);
        return frames && !frames->is_empty() ? frames : nullptr;
    }

    [[nodiscard]] StringView function_at(u64 address) const
    {
        auto const& symbol = (*m_options.symbolize)(address, true);
        return symbol.function.is_empty() ? "???"_sv : symbol.function.view();
    }

    // "<malloc in make_leaks", what was called and what called it.
    void append_allocation(StringBuilder& out, Vector<u64> const& frames) const
    {
        out.appendff("<{} in {}", function_at(frames[0]), frames.size() > 1 ? function_at(frames[1]) : "???"_sv);
    }

    void append_label(size_t block)
    {
        auto const* frames = m_options.symbolize ? stack_of(block) : nullptr;
        if (!frames) {
            m_out.appendff("{:#x}", m_blocks[block].address);
            return;
        }
        append_allocation(m_out, *frames);
        m_out.appendff(" {:#x}>", m_blocks[block].address);
    }

    static bool same_frames(Vector<u64> const* first, Vector<u64> const* second)
    {
        if (!first || !second)
            return first == second;
        if (first->size() != second->size())
            return false;
        for (size_t i = 0; i < first->size(); ++i) {
            if ((*first)[i] != (*second)[i])
                return false;
        }
        return true;
    }

    // The trees, in sets by where their first block was asked for: the most bytes first.
    ErrorOr<Vector<Group>> group_by_stack() const
    {
        Vector<Group> groups;
        for (size_t const root : m_report.roots) {
            auto const& node = m_report.nodes[root];
            auto const* frames = stack_of(node.block);
            Group* found = nullptr;
            for (auto& group : groups) {
                if (group.is_cycle == node.in_root_cycle && same_frames(group.frames, frames))
                    found = &group;
            }
            if (!found) {
                TRY(groups.try_append(Group { node.in_root_cycle, frames, {}, 0, groups.size() }));
                found = &groups.last();
            }
            TRY(found->roots.try_append(root));
            found->bytes += node.bytes;
        }
        quick_sort(groups.span(), [](Group const& a, Group const& b) {
            return a.bytes != b.bytes ? a.bytes > b.bytes : a.first_seen < b.first_seen;
        });
        return groups;
    }

    ErrorOr<void> write_stack(Group const& group)
    {
        auto const& frames = *group.frames;
        m_out.appendff("STACK OF {} INSTANCE{} OF '{}: ", group.roots.size(), group.roots.size() == 1 ? ""_sv : "S"_sv,
            group.is_cycle ? "ROOT CYCLE"_sv : "ROOT LEAK"_sv);
        append_allocation(m_out, frames);
        m_out.append(">':\n"_sv);
        for (size_t i = frames.size(); i > 0; --i) {
            auto const& symbol = (*m_options.symbolize)(frames[i - 1], true);
            m_out.appendff("{:<4}{:<38}{:#x} ", i - 1, symbol.image.is_empty() ? "???"_sv : symbol.image.view(), frames[i - 1]);
            if (symbol.function.is_empty())
                m_out.append("???"_sv);
            else
                m_out.appendff("{} + {}", symbol.function.view(), symbol.offset);
            if (m_options.sources && !symbol.file.is_empty())
                m_out.appendff("  {}:{}", symbol.file.view(), symbol.line);
            m_out.append('\n');
        }
        m_out.append("====\n"_sv);
        return {};
    }

    ErrorOr<void> write_set(Vector<size_t> const& roots)
    {
        size_t indent = top_indent;
        if (roots.size() > 1) {
            u64 count = 0;
            u64 bytes = 0;
            for (size_t const root : roots) {
                count += m_report.nodes[root].count;
                bytes += m_report.nodes[root].bytes;
            }
            append_spaces(top_indent);
            m_out.appendff("{} ({}) << TOTAL >>\n", count, TRY(format_leak_size(bytes)).view());
            indent += under_total_indent;
        }
        for (size_t i = 0; i < roots.size(); ++i) {
            bool const several = m_report.nodes[roots[i]].count > 1;
            if (several && i > 0 && !ends_with_blank_line())
                m_out.append('\n');
            TRY(write_tree(roots[i], indent));
            if (several)
                m_out.append('\n');
        }
        return {};
    }

    // Without recursion: a leaked list may be long.
    ErrorOr<void> write_tree(size_t root, size_t indent)
    {
        struct Line {
            size_t node;
            size_t depth;
            // A line saying the node points back to this block, rather than the node's own line.
            size_t back_to;
        };
        constexpr size_t own_line = ~size_t(0);
        Vector<Line> lines;
        TRY(lines.try_append(Line { root, 0, own_line }));
        while (!lines.is_empty()) {
            Line const line = lines.take_last();
            auto const& node = m_report.nodes[line.node];
            append_spaces(indent + line.depth * level_indent);
            if (line.back_to != own_line) {
                m_out.append("CYCLE BACK TO "_sv);
                append_label(line.back_to);
                m_out.appendff(" [{}]\n", m_blocks[line.back_to].size);
                continue;
            }
            m_out.appendff("{} ({}) ", node.count, TRY(format_leak_size(node.bytes)).view());
            if (node.in_root_cycle)
                m_out.append("ROOT CYCLE: "_sv);
            else if (line.depth == 0)
                m_out.append("ROOT LEAK: "_sv);
            append_label(node.block);
            m_out.appendff(" [{}]\n", m_blocks[node.block].size);
            // What it points back to comes after what's under it.
            for (size_t i = node.cycles_back.size(); i > 0; --i)
                TRY(lines.try_append(Line { line.node, line.depth + 1, node.cycles_back[i - 1] }));
            for (size_t i = node.children.size(); i > 0; --i)
                TRY(lines.try_append(Line { node.children[i - 1], line.depth + 1, own_line }));
        }
        return {};
    }

    void append_spaces(size_t count)
    {
        for (size_t i = 0; i < count; ++i)
            m_out.append(' ');
    }

    [[nodiscard]] bool ends_with_blank_line() const
    {
        auto const text = m_out.view();
        return text.length() >= 2 && text[text.length() - 1] == '\n' && text[text.length() - 2] == '\n';
    }

    void end_with_blank_line()
    {
        if (!ends_with_blank_line())
            m_out.append('\n');
    }

    Vector<HeapBlock> const& m_blocks;
    LeakReport const& m_report;
    LeaksFormatOptions const& m_options;
    StringBuilder m_out;
};

}

ErrorOr<String> format_leak_size(u64 bytes)
{
    constexpr u64 megabyte = kilobyte * 1024;
    constexpr u64 gigabyte = megabyte * 1024;
    StringBuilder out;
    if (bytes < kilobyte) {
        out.appendff("{} bytes", bytes);
        return String::from_view(out.view());
    }
    u64 unit = kilobyte;
    StringView suffix = "K"_sv;
    if (bytes >= gigabyte) {
        unit = gigabyte;
        suffix = "G"_sv;
    } else if (bytes >= megabyte) {
        unit = megabyte;
        suffix = "M"_sv;
    }
    // Three figures: 1.50K, 12.5K, 208K.
    u64 const hundredths = (bytes * 100 + unit / 2) / unit;
    u64 const tenths = (bytes * 10 + unit / 2) / unit;
    if (hundredths < 1000)
        out.appendff("{}.{:02}{}", hundredths / 100, hundredths % 100, suffix);
    else if (tenths < 1000)
        out.appendff("{}.{}{}", tenths / 10, tenths % 10, suffix);
    else
        out.appendff("{}{}", (bytes + unit / 2) / unit, suffix);
    return String::from_view(out.view());
}

ErrorOr<String> format_leaks(i32 pid, Vector<HeapBlock> const& blocks, LeakReport const& report, LeaksFormatOptions const& options)
{
    LeaksWriter writer(blocks, report, options);
    writer.write_counts(pid);
    TRY(writer.write_trees());
    return String::from_view(writer.view());
}

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibBase/Optional.h>
#include <LibBase/QuickSort.h>
#include <LibC/malloc_layout.h>
#include <LibDebug/Leaks.h>

namespace Debug {

namespace {

// A return address may be signed (AArch64's pointer authentication): its address is the rest.
constexpr u64 address_bits = 0x0000'ffff'ffff'ffff;
constexpr size_t word_size = sizeof(u64);
constexpr size_t no_place = ~size_t(0);

template<typename T>
T read_at(ReadonlyBytes bytes, size_t offset)
{
    T value {};
    __builtin_memcpy(&value, bytes.data() + offset, sizeof(T));
    return value;
}

// Each aligned word of `bytes`, which were at `start`.
template<typename Callback>
void for_each_word(ReadonlyBytes bytes, u64 start, Callback callback)
{
    size_t const first = static_cast<size_t>((word_size - start % word_size) % word_size);
    for (size_t offset = first; offset + word_size <= bytes.size(); offset += word_size)
        callback(read_at<u64>(bytes, offset));
}

// The block a value points into, if any.
class BlockIndex {
public:
    explicit BlockIndex(Vector<HeapBlock> const& blocks)
        : m_blocks(blocks)
    {
    }

    [[nodiscard]] size_t find(u64 value) const
    {
        size_t low = 0;
        size_t high = m_blocks.size();
        while (low < high) {
            size_t const middle = low + (high - low) / 2;
            if (m_blocks[middle].address <= value)
                low = middle + 1;
            else
                high = middle;
        }
        if (low == 0)
            return no_place;
        auto const& block = m_blocks[low - 1];
        return value - block.address < block.size ? low - 1 : no_place;
    }

private:
    Vector<HeapBlock> const& m_blocks;
};

// What can be got to from outside malloc's memory.
ErrorOr<Vector<bool>> mark_reachable(Vector<HeapBlock> const& blocks, BlockIndex const& index, Vector<RootMemory> const& roots,
    Vector<u64> const& registers)
{
    Vector<bool> reachable;
    TRY(reachable.try_resize(blocks.size()));
    Vector<size_t> waiting;
    ErrorOr<void> result {};
    auto see = [&](u64 value) {
        size_t const block = index.find(value);
        if (block == no_place || reachable[block])
            return;
        reachable[block] = true;
        if (auto appended = waiting.try_append(block); appended.is_error())
            result = appended.release_error();
    };
    for (auto const& root : roots)
        for_each_word(root.bytes, root.start, see);
    for (u64 const value : registers)
        see(value);
    while (!waiting.is_empty() && !result.is_error()) {
        size_t const block = waiting.take_last();
        for_each_word(blocks[block].contents, blocks[block].address, see);
    }
    TRY(result);
    return reachable;
}

// The leaked blocks (by their place among them), and which point to which.
struct LeakGraph {
    Vector<size_t> blocks;
    Vector<Vector<size_t>> edges;
    Vector<bool> points_to_itself;
};

ErrorOr<LeakGraph> graph_of(Vector<HeapBlock> const& blocks, BlockIndex const& index, Vector<bool> const& reachable)
{
    LeakGraph graph;
    Vector<size_t> place;
    TRY(place.try_resize(blocks.size()));
    for (size_t i = 0; i < blocks.size(); ++i) {
        place[i] = no_place;
        if (!reachable[i]) {
            place[i] = graph.blocks.size();
            TRY(graph.blocks.try_append(i));
        }
    }
    TRY(graph.edges.try_resize(graph.blocks.size()));
    TRY(graph.points_to_itself.try_resize(graph.blocks.size()));
    // The last node each was seen from, so each edge is there once.
    Vector<size_t> seen_from;
    TRY(seen_from.try_resize(graph.blocks.size()));
    for (auto& from : seen_from)
        from = no_place;
    ErrorOr<void> result {};
    for (size_t node = 0; node < graph.blocks.size(); ++node) {
        auto const& block = blocks[graph.blocks[node]];
        for_each_word(block.contents, block.address, [&](u64 value) {
            size_t const target = index.find(value);
            if (target == no_place || place[target] == no_place || seen_from[place[target]] == node)
                return;
            seen_from[place[target]] = node;
            if (place[target] == node)
                graph.points_to_itself[node] = true;
            if (auto appended = graph.edges[node].try_append(place[target]); appended.is_error())
                result = appended.release_error();
        });
        TRY(result);
    }
    return graph;
}

// Tarjan's: each node's strongly connected component, without recursion (a leaked list may be long).
ErrorOr<Vector<size_t>> components_of(LeakGraph const& graph, size_t& count)
{
    size_t const nodes = graph.blocks.size();
    Vector<size_t> order, low, component;
    Vector<bool> on_stack;
    TRY(order.try_resize(nodes));
    TRY(low.try_resize(nodes));
    TRY(component.try_resize(nodes));
    TRY(on_stack.try_resize(nodes));
    for (auto& number : order)
        number = no_place;
    struct Visit {
        size_t node;
        size_t next_edge;
    };
    Vector<Visit> visits;
    Vector<size_t> stack;
    size_t counter = 0;
    count = 0;
    auto enter = [&](size_t node) -> ErrorOr<void> {
        order[node] = low[node] = counter++;
        on_stack[node] = true;
        TRY(stack.try_append(node));
        return visits.try_append(Visit { node, 0 });
    };
    for (size_t start = 0; start < nodes; ++start) {
        if (order[start] != no_place)
            continue;
        TRY(enter(start));
        while (!visits.is_empty()) {
            size_t const node = visits.last().node;
            if (visits.last().next_edge < graph.edges[node].size()) {
                size_t const target = graph.edges[node][visits.last().next_edge++];
                if (order[target] == no_place)
                    TRY(enter(target));
                else if (on_stack[target])
                    low[node] = min(low[node], order[target]);
                continue;
            }
            visits.take_last();
            if (!visits.is_empty())
                low[visits.last().node] = min(low[visits.last().node], low[node]);
            if (low[node] != order[node])
                continue;
            for (;;) {
                size_t const member = stack.take_last();
                on_stack[member] = false;
                component[member] = count;
                if (member == node)
                    break;
            }
            ++count;
        }
    }
    return component;
}

class TreeBuilder {
public:
    TreeBuilder(Vector<HeapBlock> const& blocks, LeakGraph const& graph, Vector<size_t> const& component, LeakReport& report)
        : m_blocks(blocks)
        , m_graph(graph)
        , m_component(component)
        , m_report(report)
    {
    }

    ErrorOr<void> initialize()
    {
        TRY(m_claimed.try_resize(m_graph.blocks.size()));
        return m_on_path.try_resize(m_graph.blocks.size());
    }

    // From `start` down: what it points to that nothing has claimed first is under it.
    ErrorOr<size_t> build(size_t start, bool is_cycle)
    {
        size_t const root = TRY(add_node(start, is_cycle));
        struct Step {
            size_t node;
            bool leaving;
        };
        Vector<Step> steps;
        TRY(steps.try_append(Step { root, false }));
        while (!steps.is_empty()) {
            Step const step = steps.take_last();
            size_t const at = m_place_of_node[step.node];
            if (step.leaving) {
                m_on_path[at] = false;
                total_up(step.node);
                continue;
            }
            m_on_path[at] = true;
            TRY(steps.try_append(Step { step.node, true }));
            size_t const first_child = m_report.nodes[step.node].children.size();
            for (size_t const target : m_graph.edges[at]) {
                if (!m_claimed[target]) {
                    bool const in_cycle = is_cycle && m_component[target] == m_component[m_place_of_node[root]];
                    size_t const child = TRY(add_node(target, in_cycle));
                    TRY(m_report.nodes[step.node].children.try_append(child));
                } else if (m_on_path[target]) {
                    TRY(m_report.nodes[step.node].cycles_back.try_append(m_graph.blocks[target]));
                }
            }
            auto const& children = m_report.nodes[step.node].children;
            for (size_t i = children.size(); i > first_child; --i)
                TRY(steps.try_append(Step { children[i - 1], false }));
        }
        return root;
    }

private:
    ErrorOr<size_t> add_node(size_t place, bool in_root_cycle)
    {
        m_claimed[place] = true;
        LeakNode node;
        node.block = m_graph.blocks[place];
        node.in_root_cycle = in_root_cycle;
        TRY(m_report.nodes.try_append(move(node)));
        TRY(m_place_of_node.try_append(place));
        return m_report.nodes.size() - 1;
    }

    void total_up(size_t index)
    {
        auto& node = m_report.nodes[index];
        node.count = 1;
        node.bytes = m_blocks[node.block].size;
        for (size_t const child : node.children) {
            node.count += m_report.nodes[child].count;
            node.bytes += m_report.nodes[child].bytes;
        }
    }

    Vector<HeapBlock> const& m_blocks;
    LeakGraph const& m_graph;
    Vector<size_t> const& m_component;
    LeakReport& m_report;
    Vector<bool> m_claimed;
    Vector<bool> m_on_path;
    Vector<size_t> m_place_of_node;
};

// The most bytes first; of the same, the lowest address.
void sort_trees(Vector<HeapBlock> const& blocks, LeakReport& report)
{
    auto const before = [&](size_t a, size_t b) {
        auto const& first = report.nodes[a];
        auto const& second = report.nodes[b];
        if (first.bytes != second.bytes)
            return first.bytes > second.bytes;
        return blocks[first.block].address < blocks[second.block].address;
    };
    for (auto& node : report.nodes)
        quick_sort(node.children.span(), before);
    quick_sort(report.roots.span(), before);
}

}

ErrorOr<void> find_chunk_blocks(ReadonlyBytes bytes, u64 start, Vector<HeapBlock>& blocks)
{
    constexpr size_t chunk_size = VULTURE_MALLOC_CHUNK_SIZE;
    constexpr size_t header_size = VULTURE_MALLOC_HEADER_SIZE;
    for (size_t chunk = 0; chunk + chunk_size <= bytes.size(); chunk += chunk_size) {
        // Every block of a chunk has a header from when it was made, the first too.
        auto const first = read_at<vulture_malloc_header>(bytes, chunk);
        if (first.size_class >= VULTURE_MALLOC_CLASS_COUNT)
            continue;
        size_t const block_size = size_t(1) << (first.size_class + VULTURE_MALLOC_SMALLEST_SHIFT);
        for (size_t offset = chunk; offset + block_size <= chunk + chunk_size; offset += block_size) {
            auto const header = read_at<vulture_malloc_header>(bytes, offset);
            if (header.magic != VULTURE_MALLOC_USED_MAGIC || header.size_class != first.size_class || header.size != block_size - header_size)
                continue;
            TRY(blocks.try_append(HeapBlock { start + offset + header_size, header.size, bytes.slice(offset + header_size, header.size) }));
        }
    }
    return {};
}

ErrorOr<void> find_large_block(ReadonlyBytes bytes, u64 start, Vector<HeapBlock>& blocks)
{
    constexpr size_t header_size = VULTURE_MALLOC_HEADER_SIZE;
    if (bytes.size() < header_size)
        return {};
    auto const header = read_at<vulture_malloc_header>(bytes, 0);
    if (header.magic != VULTURE_MALLOC_USED_MAGIC || header.size_class != VULTURE_MALLOC_LARGE_CLASS || header.size > bytes.size() - header_size)
        return {};
    return blocks.try_append(HeapBlock { start + header_size, header.size, bytes.slice(header_size, header.size) });
}

ErrorOr<AllocationStacks> read_allocation_stacks(ReadonlyBytes log)
{
    constexpr size_t header_size = sizeof(vulture_malloc_stack_log);
    constexpr size_t entry_size = sizeof(vulture_malloc_stack_entry);
    if (log.size() < header_size)
        return Error::from_string_literal("not malloc's stack log");
    auto const header = read_at<vulture_malloc_stack_log>(log, 0);
    bool const power_of_two = header.capacity != 0 && (header.capacity & (header.capacity - 1)) == 0;
    if (header.magic != VULTURE_MALLOC_STACK_LOG_MAGIC || header.frames != VULTURE_MALLOC_STACK_FRAMES || !power_of_two
        || header.capacity > (log.size() - header_size) / entry_size)
        return Error::from_string_literal("not malloc's stack log");
    AllocationStacks stacks;
    for (u64 i = 0; i < header.capacity; ++i) {
        auto const entry = read_at<vulture_malloc_stack_entry>(log, header_size + static_cast<size_t>(i) * entry_size);
        if (entry.address == VULTURE_MALLOC_STACK_EMPTY || entry.address == VULTURE_MALLOC_STACK_REMOVED)
            continue;
        Vector<u64> frames;
        for (u64 frame = 0; frame < entry.count && frame < VULTURE_MALLOC_STACK_FRAMES; ++frame) {
            // The outermost function's caller is 0, signed or not: where the thread began.
            u64 const address = entry.frames[frame] & address_bits;
            if (address == 0)
                break;
            TRY(frames.try_append(address));
        }
        TRY(stacks.try_set(entry.address, move(frames)));
    }
    return stacks;
}

ErrorOr<LeakReport> find_leaks(Vector<HeapBlock> const& blocks, Vector<RootMemory> const& roots, Vector<u64> const& registers)
{
    BlockIndex const index(blocks);
    LeakReport report;
    for (auto const& block : blocks) {
        ++report.blocks_in_use;
        report.bytes_in_use += block.size;
    }
    auto const reachable = TRY(mark_reachable(blocks, index, roots, registers));
    auto const graph = TRY(graph_of(blocks, index, reachable));
    for (size_t const block : graph.blocks) {
        ++report.leaked_blocks;
        report.leaked_bytes += blocks[block].size;
    }
    size_t component_count = 0;
    auto const component = TRY(components_of(graph, component_count));

    // Where a tree starts: components nothing outside them points to. Its lowest block, and whether it's a cycle.
    Vector<bool> pointed_to;
    Vector<size_t> lowest, members;
    TRY(pointed_to.try_resize(component_count));
    TRY(lowest.try_resize(component_count));
    TRY(members.try_resize(component_count));
    for (auto& place : lowest)
        place = no_place;
    for (size_t node = 0; node < graph.blocks.size(); ++node) {
        size_t const own = component[node];
        ++members[own];
        if (lowest[own] == no_place || graph.blocks[node] < graph.blocks[lowest[own]])
            lowest[own] = node;
        for (size_t const target : graph.edges[node]) {
            if (component[target] != own)
                pointed_to[component[target]] = true;
        }
    }
    TreeBuilder builder(blocks, graph, component, report);
    TRY(builder.initialize());
    for (size_t own = 0; own < component_count; ++own) {
        if (pointed_to[own])
            continue;
        bool const is_cycle = members[own] > 1 || graph.points_to_itself[lowest[own]];
        TRY(report.roots.try_append(TRY(builder.build(lowest[own], is_cycle))));
    }
    sort_trees(blocks, report);
    return report;
}

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibC/malloc_layout.h>
#include <LibDebug/Leaks.h>
#include <LibTest/TestCase.h>

// What leaks finds in a process's memory, and how it says so: the trees here are what a Mac's leaks wrote (on macOS 26)
// of a program that leaked the same shapes. /usr/tests/leaks runs it on a real process.

namespace {

// A block's contents: words, each maybe a pointer.
struct Contents {
    Vector<u8> bytes;
};

Contents words(Vector<u64> const& values, size_t size)
{
    Contents made;
    MUST(made.bytes.try_resize(size));
    __builtin_memset(made.bytes.data(), 0, size);
    for (size_t i = 0; i < values.size() && (i + 1) * 8 <= size; ++i)
        __builtin_memcpy(made.bytes.data() + i * 8, &values[i], 8);
    return made;
}

template<typename... Values>
Vector<u64> list(Values... values)
{
    Vector<u64> made;
    (made.append(static_cast<u64>(values)), ...);
    return made;
}

// Blocks, each with what it holds (kept alive by `kept`), in address order.
struct Heap {
    Vector<Contents> kept;
    Vector<Debug::HeapBlock> blocks;

    void add(u64 address, u64 size, Vector<u64> const& pointers = {})
    {
        kept.append(words(pointers, static_cast<size_t>(size)));
        blocks.append(Debug::HeapBlock { address, size, {} });
    }

    // After all are added (their contents don't move any more).
    void finish()
    {
        for (size_t i = 0; i < blocks.size(); ++i)
            blocks[i].contents = kept[i].bytes.span();
    }
};

String report_of(Heap& heap, Vector<u64> const& root_words, Vector<u64> const& registers, Debug::LeaksFormatOptions const& options = {})
{
    heap.finish();
    auto const root_memory = words(root_words, root_words.size() * 8);
    Vector<Debug::RootMemory> roots;
    roots.append(Debug::RootMemory { 0x7000'0000, root_memory.bytes.span() });
    auto const report = MUST(Debug::find_leaks(heap.blocks, roots, registers));
    return MUST(Debug::format_leaks(42, heap.blocks, report, options));
}

// What leaks wrote of leaker.c: a leak with a child and a grandchild, a cycle of three, a lone leak and a large one.
Heap the_first_program()
{
    Heap heap;
    heap.add(0x1000, 32, list(0x2000));     // A: points to B.
    heap.add(0x2000, 64, list(0, 0x3008));  // B: into the middle of C.
    heap.add(0x3000, 16);                   // C.
    heap.add(0x4000, 32, list(0x5000));     // X -> Y.
    heap.add(0x5000, 32, list(0x6000));     // Y -> Z.
    heap.add(0x6000, 32, list(0x4000));     // Z -> X.
    heap.add(0x7000, 48);                   // L, alone.
    heap.add(0x8000, 100, list(0xa000));    // K, kept from the roots; it keeps S.
    heap.add(0x9000, 16);                   // R, kept by a register.
    heap.add(0xa000, 32);                   // S.
    heap.add(0x100000, 212992);             // G, large.
    return heap;
}

Debug::ProfileSymbol symbol_named(StringView function, u64 offset, StringView image, StringView file = {}, u32 line = 0)
{
    Debug::ProfileSymbol symbol;
    symbol.function = MUST(String::from_view(function));
    symbol.offset = offset;
    symbol.image = MUST(String::from_view(image));
    symbol.file = MUST(String::from_view(file));
    symbol.line = line;
    return symbol;
}

}

TEST_CASE(sizes_are_said_as_a_mac_says_them)
{
    EXPECT_EQ(MUST(Debug::format_leak_size(112)).view(), "112 bytes"_sv);
    EXPECT_EQ(MUST(Debug::format_leak_size(1023)).view(), "1023 bytes"_sv);
    EXPECT_EQ(MUST(Debug::format_leak_size(1024)).view(), "1.00K"_sv);
    EXPECT_EQ(MUST(Debug::format_leak_size(1328)).view(), "1.30K"_sv);
    EXPECT_EQ(MUST(Debug::format_leak_size(1536)).view(), "1.50K"_sv);
    EXPECT_EQ(MUST(Debug::format_leak_size(12800)).view(), "12.5K"_sv);
    EXPECT_EQ(MUST(Debug::format_leak_size(213248)).view(), "208K"_sv);
    EXPECT_EQ(MUST(Debug::format_leak_size(2510384)).view(), "2.39M"_sv);
}

TEST_CASE(leaks_cycles_and_what_is_under_them)
{
    auto heap = the_first_program();
    auto const written = report_of(heap, list(0x1234, 0x8010), list(0x9008));
    EXPECT_EQ(written.view(), "Process 42: 11 nodes malloced for 209 KB\n"
                              "Process 42: 8 leaks for 213248 total leaked bytes.\n"
                              "\n"
                              "    8 (208K) << TOTAL >>\n"
                              "      1 (208K) ROOT LEAK: 0x100000 [212992]\n"
                              "\n"
                              "      3 (112 bytes) ROOT LEAK: 0x1000 [32]\n"
                              "         2 (80 bytes) 0x2000 [64]\n"
                              "            1 (16 bytes) 0x3000 [16]\n"
                              "\n"
                              "      3 (96 bytes) ROOT CYCLE: 0x4000 [32]\n"
                              "         2 (64 bytes) ROOT CYCLE: 0x5000 [32]\n"
                              "            1 (32 bytes) ROOT CYCLE: 0x6000 [32]\n"
                              "               CYCLE BACK TO 0x4000 [32]\n"
                              "\n"
                              "      1 (48 bytes) ROOT LEAK: 0x7000 [48]\n"
                              "\n"_sv);
}

TEST_CASE(one_tree_has_no_total_and_goes_down_three_at_a_time)
{
    Heap heap;
    for (u64 i = 0; i < 4; ++i)
        heap.add(0x1000 + i * 0x10, 16, i < 3 ? list(0x1000 + (i + 1) * 0x10) : Vector<u64> {});
    auto const written = report_of(heap, {}, {});
    EXPECT_EQ(written.view(), "Process 42: 4 nodes malloced for 1 KB\n"
                              "Process 42: 4 leaks for 64 total leaked bytes.\n"
                              "\n"
                              "    4 (64 bytes) ROOT LEAK: 0x1000 [16]\n"
                              "       3 (48 bytes) 0x1010 [16]\n"
                              "          2 (32 bytes) 0x1020 [16]\n"
                              "             1 (16 bytes) 0x1030 [16]\n"
                              "\n"_sv);
}

TEST_CASE(lone_leaks_are_listed_together)
{
    Heap heap;
    heap.add(0x1000, 96, list(0x2000, 0x2100));
    heap.add(0x2000, 112);
    heap.add(0x2100, 112);
    heap.add(0x3000, 1024);
    heap.add(0x4000, 1280);
    auto const written = report_of(heap, {}, {});
    EXPECT_EQ(written.view(), "Process 42: 5 nodes malloced for 3 KB\n"
                              "Process 42: 5 leaks for 2624 total leaked bytes.\n"
                              "\n"
                              "    5 (2.56K) << TOTAL >>\n"
                              "      1 (1.25K) ROOT LEAK: 0x4000 [1280]\n"
                              "      1 (1.00K) ROOT LEAK: 0x3000 [1024]\n"
                              "\n"
                              "      3 (320 bytes) ROOT LEAK: 0x1000 [96]\n"
                              "         1 (112 bytes) 0x2000 [112]\n"
                              "         1 (112 bytes) 0x2100 [112]\n"
                              "\n"_sv);
}

TEST_CASE(nothing_leaked)
{
    Heap heap;
    heap.add(0x1000, 16);
    auto const written = report_of(heap, list(0x1000), {});
    EXPECT_EQ(written.view(), "Process 42: 1 node malloced for 1 KB\nProcess 42: 0 leaks for 0 total leaked bytes.\n\n"_sv);
}

TEST_CASE(a_block_that_points_to_itself_is_a_cycle)
{
    Heap heap;
    heap.add(0x1000, 32, list(0x1000));
    auto const written = report_of(heap, {}, {});
    EXPECT(written.view().ends_with("\n    1 (32 bytes) ROOT CYCLE: 0x1000 [32]\n       CYCLE BACK TO 0x1000 [32]\n\n"_sv));
}

TEST_CASE(leaks_from_one_place_are_under_its_stack)
{
    Heap heap;
    heap.add(0x1000, 32);
    heap.add(0x2000, 48);
    heap.add(0x3000, 64);
    heap.add(0x4000, 16);
    Debug::AllocationStacks stacks;
    auto const lose = list(0x188e1c178, 0x10494c480, 0x10494c42c, 0x188c33da4);
    u64 const from_lose[] = { 0x1000, 0x2000, 0x3000 };
    for (u64 const address : from_lose)
        MUST(stacks.try_set(address, Vector<u64>(lose)));
    MUST(stacks.try_set(0x4000, list(0x188e1c200, 0x10494c4a0, 0x10494c42c, 0x188c33da4)));

    auto const malloc_symbol = symbol_named("malloc"_sv, 152, "libSystem.B.dylib"_sv);
    auto const calloc_symbol = symbol_named("calloc"_sv, 36, "libSystem.B.dylib"_sv);
    auto const lose_symbol = symbol_named("lose"_sv, 64, "same"_sv, "same.c"_sv, 6);
    auto const keep_symbol = symbol_named("keep"_sv, 20, "same"_sv, "same.c"_sv, 9);
    auto const main_symbol = symbol_named("main"_sv, 28, "same"_sv, "same.c"_sv, 13);
    auto const start_symbol = symbol_named("start"_sv, 6992, "dyld"_sv);
    Debug::SampleSymbolizer const symbolize = [&](u64 address, bool) -> Debug::ProfileSymbol const& {
        switch (address) {
        case 0x188e1c178:
            return malloc_symbol;
        case 0x188e1c200:
            return calloc_symbol;
        case 0x10494c480:
            return lose_symbol;
        case 0x10494c4a0:
            return keep_symbol;
        case 0x10494c42c:
            return main_symbol;
        default:
            return start_symbol;
        }
    };
    Debug::LeaksFormatOptions options;
    options.stacks = &stacks;
    options.symbolize = &symbolize;
    auto const written = report_of(heap, {}, {}, options);
    EXPECT_EQ(written.view(), "Process 42: 4 nodes malloced for 1 KB\n"
                              "Process 42: 4 leaks for 160 total leaked bytes.\n"
                              "\n"
                              "STACK OF 3 INSTANCES OF 'ROOT LEAK: <malloc in lose>':\n"
                              "3   dyld                                  0x188c33da4 start + 6992\n"
                              "2   same                                  0x10494c42c main + 28  same.c:13\n"
                              "1   same                                  0x10494c480 lose + 64  same.c:6\n"
                              "0   libSystem.B.dylib                     0x188e1c178 malloc + 152\n"
                              "====\n"
                              "    3 (144 bytes) << TOTAL >>\n"
                              "      1 (64 bytes) ROOT LEAK: <malloc in lose 0x3000> [64]\n"
                              "      1 (48 bytes) ROOT LEAK: <malloc in lose 0x2000> [48]\n"
                              "      1 (32 bytes) ROOT LEAK: <malloc in lose 0x1000> [32]\n"
                              "\n"
                              "STACK OF 1 INSTANCE OF 'ROOT LEAK: <calloc in keep>':\n"
                              "3   dyld                                  0x188c33da4 start + 6992\n"
                              "2   same                                  0x10494c42c main + 28  same.c:13\n"
                              "1   same                                  0x10494c4a0 keep + 20  same.c:9\n"
                              "0   libSystem.B.dylib                     0x188e1c200 calloc + 36\n"
                              "====\n"
                              "    1 (16 bytes) ROOT LEAK: <calloc in keep 0x4000> [16]\n"
                              "\n"_sv);

    options.sources = false;
    auto const without_sources = report_of(heap, {}, {}, options);
    EXPECT(without_sources.view().contains("2   same                                  0x10494c42c main + 28\n"_sv));
}

TEST_CASE(blocks_are_found_in_mallocs_memory)
{
    // A chunk of 64-byte blocks (class 1): the second and fourth given out.
    Vector<u8> chunk;
    MUST(chunk.try_resize(VULTURE_MALLOC_CHUNK_SIZE));
    __builtin_memset(chunk.data(), 0, chunk.size());
    for (size_t offset = 0; offset < chunk.size(); offset += 64) {
        bool const used = offset == 64 || offset == 192;
        vulture_malloc_header header { used ? VULTURE_MALLOC_USED_MAGIC : VULTURE_MALLOC_FREE_MAGIC, 1, 64 - VULTURE_MALLOC_HEADER_SIZE };
        __builtin_memcpy(chunk.data() + offset, &header, sizeof(header));
    }
    Vector<Debug::HeapBlock> blocks;
    MUST(Debug::find_chunk_blocks(chunk.span(), 0x50000, blocks));
    EXPECT_EQ(blocks.size(), size_t(2));
    EXPECT_EQ(blocks[0].address, u64(0x50000 + 64 + 16));
    EXPECT_EQ(blocks[0].size, u64(48));
    EXPECT_EQ(blocks[1].address, u64(0x50000 + 192 + 16));
    EXPECT_EQ(blocks[1].contents.data(), chunk.data() + 192 + 16);

    // A large one, and memory that's neither.
    Vector<u8> large;
    MUST(large.try_resize(8192));
    vulture_malloc_header header { VULTURE_MALLOC_USED_MAGIC, VULTURE_MALLOC_LARGE_CLASS, 8192 - VULTURE_MALLOC_HEADER_SIZE };
    __builtin_memcpy(large.data(), &header, sizeof(header));
    MUST(Debug::find_large_block(large.span(), 0x90000, blocks));
    EXPECT_EQ(blocks.size(), size_t(3));
    EXPECT_EQ(blocks[2].address, u64(0x90010));
    EXPECT_EQ(blocks[2].size, u64(8176));
    header.size = 9000;
    __builtin_memcpy(large.data(), &header, sizeof(header));
    MUST(Debug::find_large_block(large.span(), 0x90000, blocks));
    EXPECT_EQ(blocks.size(), size_t(3));
}

TEST_CASE(the_stack_log_is_read)
{
    constexpr size_t capacity = 4;
    Vector<u8> log;
    MUST(log.try_resize(sizeof(vulture_malloc_stack_log) + capacity * sizeof(vulture_malloc_stack_entry)));
    __builtin_memset(log.data(), 0, log.size());
    vulture_malloc_stack_log header { VULTURE_MALLOC_STACK_LOG_MAGIC, VULTURE_MALLOC_STACK_FRAMES, capacity, 1, 2 };
    __builtin_memcpy(log.data(), &header, sizeof(header));
    vulture_malloc_stack_entry entry {};
    entry.address = 0x1000;
    entry.count = 3;
    entry.frames[0] = 0x00ab'0000'1234'5678; // Signed.
    entry.frames[1] = 0x400;
    // Where the thread began: a 0, signed.
    entry.frames[2] = 0x0012'0000'0000'0000;
    __builtin_memcpy(log.data() + sizeof(header) + sizeof(entry), &entry, sizeof(entry));
    entry.address = VULTURE_MALLOC_STACK_REMOVED;
    __builtin_memcpy(log.data() + sizeof(header) + 2 * sizeof(entry), &entry, sizeof(entry));

    auto const stacks = MUST(Debug::read_allocation_stacks(log.span()));
    EXPECT_EQ(stacks.size(), size_t(1));
    auto const* frames = stacks.get(0x1000);
    EXPECT(frames != nullptr);
    EXPECT_EQ(frames->size(), size_t(2));
    EXPECT_EQ((*frames)[0], u64(0x1234'5678));
    EXPECT(Debug::read_allocation_stacks(log.span().slice(0, 100)).is_error());
}

TEST_CASE(a_long_leaked_list_and_a_long_cycle)
{
    // Deeper than any recursion would go.
    constexpr u64 length = 100000;
    Heap heap;
    for (u64 i = 0; i < length; ++i)
        heap.add(0x100000 + i * 0x20, 16, list(i + 1 < length ? 0x100000 + (i + 1) * 0x20 : 0x100000));
    heap.finish();
    auto const report = MUST(Debug::find_leaks(heap.blocks, {}, {}));
    EXPECT_EQ(report.leaked_blocks, length);
    EXPECT_EQ(report.roots.size(), size_t(1));
    auto const& root = report.nodes[report.roots[0]];
    EXPECT(root.in_root_cycle);
    EXPECT_EQ(root.count, length);
}

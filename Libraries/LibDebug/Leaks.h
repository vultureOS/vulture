/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/HashMap.h>
#include <LibBase/Span.h>
#include <LibBase/String.h>
#include <LibBase/Vector.h>
#include <LibDebug/SampleReport.h>

// What `leaks` finds, as a Mac's does: the blocks malloc gave out that nothing points to any more. Everything that isn't
// malloc's (data, stacks from where each thread is, other memory) and every thread's registers are looked through for
// anything that could be a pointer into a block, the start of one or anywhere in it; so is each block found so, and so
// on. What's left was leaked. Leaked blocks that no other leaked block points to are root leaks; leaked blocks that only
// point to each other are root cycles; under each is what's found through it (Documentation/Profiling.md).

namespace Debug {

// A block that's out: where it is, how much it holds, and what it holds.
struct HeapBlock {
    u64 address { 0 };
    u64 size { 0 };
    ReadonlyBytes contents;
};

// The blocks given out in `bytes` of malloc's chunks (memory it tagged MALLOC_TINY or MALLOC_SMALL) from `start`.
ErrorOr<void> find_chunk_blocks(ReadonlyBytes bytes, u64 start, Vector<HeapBlock>&);
// The block that's a large mapping of its own (MALLOC_LARGE): its first bytes, from `start`.
ErrorOr<void> find_large_block(ReadonlyBytes bytes, u64 start, Vector<HeapBlock>&);

// With MallocStackLogging, where each block that's out was asked for (malloc_layout.h): its return addresses, from the
// function that was called out, signatures taken off.
using AllocationStacks = HashMap<u64, Vector<u64>>;
ErrorOr<AllocationStacks> read_allocation_stacks(ReadonlyBytes log);

// Memory of the process that isn't malloc's: where it was, and what was there.
struct RootMemory {
    u64 start { 0 };
    ReadonlyBytes bytes;
};

// A leaked block in a tree: the blocks found through it that weren't found first through another, and those of the
// blocks on its way down that it points back to.
struct LeakNode {
    // Into the blocks find_leaks was given.
    size_t block { 0 };
    Vector<size_t> children;
    Vector<size_t> cycles_back;
    // One of the blocks of the cycle a tree starts from.
    bool in_root_cycle { false };
    // It and all under it.
    u64 count { 0 };
    u64 bytes { 0 };
};

struct LeakReport {
    u64 blocks_in_use { 0 };
    u64 bytes_in_use { 0 };
    u64 leaked_blocks { 0 };
    u64 leaked_bytes { 0 };
    Vector<LeakNode> nodes;
    // Each tree's first node, the most bytes first; each node's children the same.
    Vector<size_t> roots;
};

// `blocks` sorted by address, none overlapping.
ErrorOr<LeakReport> find_leaks(Vector<HeapBlock> const& blocks, Vector<RootMemory> const& roots, Vector<u64> const& registers);

struct LeaksFormatOptions {
    // Where the blocks were asked for, to say so; and how to name a return address.
    AllocationStacks const* stacks { nullptr };
    SampleSymbolizer const* symbolize { nullptr };
    // sourceFile:lineNumber after each frame.
    bool sources { true };
};

// What comes after "leaks Report Version: 4.0": the counts, then each tree (under where it was asked for, with stacks).
ErrorOr<String> format_leaks(i32 pid, Vector<HeapBlock> const&, LeakReport const&, LeaksFormatOptions const& = {});

// "112 bytes", "1.50K", "208K", "2.39M": a size, as a leak tree says it.
ErrorOr<String> format_leak_size(u64 bytes);

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// What malloc's memory looks like from outside: for `leaks`, which reads it through ptrace (Libraries/LibDebug/Leaks.cpp),
// as a Mac's reads a malloc zone. Only numbers and structures, so the host's tests can use it too.
//
// Small blocks come from chunks of VULTURE_MALLOC_CHUNK_SIZE bytes, each chunk of one size class: blocks of
// 1 << (class + VULTURE_MALLOC_SMALLEST_SHIFT) bytes, header and all, one after another from the chunk's start. A chunk
// is mapped with VM_MAKE_TAG(VM_MEMORY_MALLOC_TINY) for classes up to VULTURE_MALLOC_LAST_TINY_CLASS, and
// VM_MEMORY_MALLOC_SMALL above. A large block is a mapping of its own, VM_MEMORY_MALLOC_LARGE, with its header first.
// A block's header is just before what malloc returned.

#define VULTURE_MALLOC_USED_MAGIC 0x6d616c6cu // "mall"
#define VULTURE_MALLOC_FREE_MAGIC 0x66726565u // "free"
#define VULTURE_MALLOC_HEADER_SIZE 16
#define VULTURE_MALLOC_CLASS_COUNT 10 // 32 .. 16384 bytes.
#define VULTURE_MALLOC_SMALLEST_SHIFT 5
#define VULTURE_MALLOC_LAST_TINY_CLASS 5 // 1024 bytes.
#define VULTURE_MALLOC_CHUNK_SIZE (64 * 1024)
#define VULTURE_MALLOC_LARGE_CLASS 0xffu

struct vulture_malloc_header {
    unsigned int magic;
    unsigned int size_class;
    unsigned long long size; // What it holds, past the header.
};

// With MallocStackLogging, where each block that's out was asked for, as a Mac's "lite" logging keeps it: one mapping,
// VM_MAKE_TAG(VM_MEMORY_ANALYSIS_TOOL), this header and then `capacity` entries, a table keyed by the block's address
// (see vulture_malloc_stack_slot). An entry's address is VULTURE_MALLOC_STACK_EMPTY if never used, and
// VULTURE_MALLOC_STACK_REMOVED once its block's freed.

#define VULTURE_MALLOC_STACK_LOG_MAGIC 0x314c534du // "MSL1"
#define VULTURE_MALLOC_STACK_FRAMES 30
#define VULTURE_MALLOC_STACK_EMPTY 0ull
#define VULTURE_MALLOC_STACK_REMOVED 1ull

struct vulture_malloc_stack_log {
    unsigned int magic;
    unsigned int frames;         // VULTURE_MALLOC_STACK_FRAMES.
    unsigned long long capacity; // Entries: a power of two.
    unsigned long long live;
    unsigned long long used; // Live, and removed.
};

struct vulture_malloc_stack_entry {
    unsigned long long address;
    unsigned long long count;
    // Return addresses (signed ones still signed): the first into the function that was called (malloc, calloc,
    // realloc), the next into its caller, and so on out.
    unsigned long long frames[VULTURE_MALLOC_STACK_FRAMES];
};

// Where a block's entry is looked for first; then each after it, round to the start.
static inline unsigned long long vulture_malloc_stack_slot(unsigned long long address, unsigned long long capacity)
{
    return ((address >> 4) * 0x9e3779b97f4a7c15ull >> 20) & (capacity - 1);
}

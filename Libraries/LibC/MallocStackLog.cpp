/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "MallocStackLog.h"
#include "malloc_layout.h"
#include <mach/vm_statistics.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

// The table's one mapping, tagged so `leaks` finds it (and leaves it out of what it looks through for pointers: every
// block's address is in it). An open-addressed hash table; a freed block's entry is marked removed, and the table's
// made again, bigger if it has to be, when three quarters of it have been used.

namespace LibC::MallocStackLog {

namespace {

// What the table holds (malloc_layout.h): its addresses and frames.
using Word = unsigned long long;

constexpr size_t first_capacity = 1024;
// Frame records further apart than this are taken for nonsense, and the walk out ends.
constexpr uintptr_t largest_frame = 64 * 1024 * 1024;

vulture_malloc_stack_log* s_log = nullptr;

vulture_malloc_stack_entry* entries_of(vulture_malloc_stack_log* log)
{
    return reinterpret_cast<vulture_malloc_stack_entry*>(log + 1);
}

size_t mapping_size(size_t capacity)
{
    return sizeof(vulture_malloc_stack_log) + capacity * sizeof(vulture_malloc_stack_entry);
}

// Its entries are all empty: what mmap gives is zeroed.
vulture_malloc_stack_log* create(size_t capacity)
{
    void* memory = mmap(nullptr, mapping_size(capacity), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
        VM_MAKE_TAG(VM_MEMORY_ANALYSIS_TOOL), 0);
    if (memory == MAP_FAILED)
        return nullptr;
    auto* log = static_cast<vulture_malloc_stack_log*>(memory);
    log->magic = VULTURE_MALLOC_STACK_LOG_MAGIC;
    log->frames = VULTURE_MALLOC_STACK_FRAMES;
    log->capacity = capacity;
    return log;
}

void insert(vulture_malloc_stack_log* log, Word address, Word const* frames, Word count)
{
    auto* entries = entries_of(log);
    Word const mask = log->capacity - 1;
    for (Word slot = vulture_malloc_stack_slot(address, log->capacity);; slot = (slot + 1) & mask) {
        auto& entry = entries[slot];
        if (entry.address != VULTURE_MALLOC_STACK_EMPTY && entry.address != VULTURE_MALLOC_STACK_REMOVED)
            continue;
        if (entry.address == VULTURE_MALLOC_STACK_EMPTY)
            ++log->used;
        entry.address = address;
        entry.count = count;
        memcpy(entry.frames, frames, count * sizeof(Word));
        ++log->live;
        return;
    }
}

// Made again, without what's been removed, and twice the size if more than half of it is still in use.
bool remake()
{
    size_t capacity = first_capacity;
    if (s_log) {
        capacity = s_log->capacity;
        if ((s_log->live + 1) * 2 > capacity)
            capacity *= 2;
    }
    auto* made = create(capacity);
    if (!made)
        return false;
    if (s_log) {
        auto* entries = entries_of(s_log);
        for (Word i = 0; i < s_log->capacity; ++i) {
            auto const& entry = entries[i];
            if (entry.address != VULTURE_MALLOC_STACK_EMPTY && entry.address != VULTURE_MALLOC_STACK_REMOVED)
                insert(made, entry.address, entry.frames, entry.count);
        }
        munmap(s_log, mapping_size(s_log->capacity));
    }
    s_log = made;
    return true;
}

// Return addresses, from `frame`'s on out, along the frame records: each is [the caller's record, return address], and
// the outermost's caller's is 0.
Word walk(void* frame, Word (&frames)[VULTURE_MALLOC_STACK_FRAMES])
{
    Word count = 0;
    auto const* record = static_cast<uintptr_t const*>(frame);
    while (record && count < VULTURE_MALLOC_STACK_FRAMES) {
        uintptr_t const return_address = record[1];
        if (return_address == 0)
            break;
        frames[count++] = return_address;
        uintptr_t const here = reinterpret_cast<uintptr_t>(record);
        uintptr_t const next = record[0];
        if (next <= here || next - here > largest_frame || next % alignof(uintptr_t) != 0)
            break;
        record = reinterpret_cast<uintptr_t const*>(next);
    }
    return count;
}

}

void record(void* block, void* frame)
{
    if ((!s_log || (s_log->used + 1) * 4 > s_log->capacity * 3) && !remake())
        return;
    Word frames[VULTURE_MALLOC_STACK_FRAMES];
    Word const count = walk(frame, frames);
    insert(s_log, reinterpret_cast<uintptr_t>(block), frames, count);
}

void forget(void* block)
{
    if (!s_log)
        return;
    auto* entries = entries_of(s_log);
    Word const address = reinterpret_cast<uintptr_t>(block);
    Word const mask = s_log->capacity - 1;
    for (Word slot = vulture_malloc_stack_slot(address, s_log->capacity);; slot = (slot + 1) & mask) {
        auto& entry = entries[slot];
        if (entry.address == VULTURE_MALLOC_STACK_EMPTY)
            return;
        if (entry.address == address) {
            entry.address = VULTURE_MALLOC_STACK_REMOVED;
            --s_log->live;
            return;
        }
    }
}

}

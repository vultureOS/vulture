/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "Lock.h"
#include "MallocStackLog.h"
#include "malloc_layout.h"
#include <Kernel/API/POSIX/profile.h>
#include <LibSystem/Syscall.h>
#include <errno.h>
#include <mach/vm_statistics.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>

// Small blocks (up to 16 KiB with their header) come from size classes
// carved out of 64 KiB chunks; larger ones are mappings of their own.
// Every block starts with a 16-byte header, which keeps payloads 16-byte
// aligned and lets free() catch bad and double frees. One lock guards the
// free lists.
//
// How it's laid out is in malloc_layout.h, for `leaks`, which reads it from outside: chunks and large blocks are mapped
// with a Mac's tags for them, MALLOC_TINY, MALLOC_SMALL and MALLOC_LARGE.
//
// With MallocStackLogging in its environment, as on a Mac, each block that's handed out or freed is told to the
// process's profile, if it has one that wants allocations (Documentation/Profiling.md), and where each block that's out
// was asked for is kept for `leaks` (MallocStackLog.h).

namespace {

constexpr uint32_t used_magic = VULTURE_MALLOC_USED_MAGIC;
constexpr uint32_t free_magic = VULTURE_MALLOC_FREE_MAGIC;
constexpr size_t header_size = VULTURE_MALLOC_HEADER_SIZE;
constexpr size_t class_count = VULTURE_MALLOC_CLASS_COUNT;
constexpr size_t smallest_shift = VULTURE_MALLOC_SMALLEST_SHIFT;
constexpr size_t chunk_size = VULTURE_MALLOC_CHUNK_SIZE;
constexpr uint32_t large_class = VULTURE_MALLOC_LARGE_CLASS;
constexpr size_t page_size = 4096;

using Header = vulture_malloc_header;

static_assert(sizeof(Header) == header_size);

bool s_logging_stacks = false;

void tell_profile(unsigned kind, void* pointer, size_t size)
{
    (void)System::syscall(System::Syscall::profile_event, kind, reinterpret_cast<unsigned long>(pointer), 0, 0, size);
}

// "0" and "NO" are as good as not saying.
bool says_yes(char const* value)
{
    return *value && strcmp(value, "0") != 0 && strcasecmp(value, "NO") != 0;
}

struct FreeBlock {
    Header header;
    FreeBlock* next;
};

FreeBlock* s_free_lists[class_count];
LibC::Lock s_lock;

size_t class_for(size_t total)
{
    size_t size_class = 0;
    while ((size_t(1) << (size_class + smallest_shift)) < total)
        ++size_class;
    return size_class;
}

[[noreturn]] void corrupted(char const* what, void* pointer)
{
    fprintf(stderr, "malloc: %s at %p\n", what, pointer);
    abort();
}

bool refill(size_t size_class)
{
    int const tag = size_class <= VULTURE_MALLOC_LAST_TINY_CLASS ? VM_MEMORY_MALLOC_TINY : VM_MEMORY_MALLOC_SMALL;
    void* chunk = mmap(nullptr, chunk_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, VM_MAKE_TAG(tag), 0);
    if (chunk == MAP_FAILED)
        return false;
    size_t block_size = size_t(1) << (size_class + smallest_shift);
    for (size_t offset = 0; offset + block_size <= chunk_size; offset += block_size) {
        auto* block = reinterpret_cast<FreeBlock*>(static_cast<char*>(chunk) + offset);
        block->header = { free_magic, static_cast<uint32_t>(size_class), block_size - header_size };
        block->next = s_free_lists[size_class];
        s_free_lists[size_class] = block;
    }
    return true;
}

}

extern "C" {

// Whether it's keeping where each block was asked for.
bool __malloc_initialize(char** envp)
{
    static char const name[] = "MallocStackLogging=";
    for (char** variable = envp; variable && *variable; ++variable) {
        if (strncmp(*variable, name, sizeof(name) - 1) == 0)
            s_logging_stacks = says_yes(*variable + sizeof(name) - 1);
    }
    return s_logging_stacks;
}

static void* allocate(size_t size)
{
    if (size == 0)
        size = 1;
    if (size > SIZE_MAX - page_size - header_size) {
        errno = ENOMEM;
        return nullptr;
    }
    size_t total = size + header_size;
    if (total > (size_t(1) << (class_count - 1 + smallest_shift))) {
        size_t mapping = (total + page_size - 1) & ~(page_size - 1);
        void* memory = mmap(nullptr, mapping, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, VM_MAKE_TAG(VM_MEMORY_MALLOC_LARGE), 0);
        if (memory == MAP_FAILED) {
            errno = ENOMEM;
            return nullptr;
        }
        auto* header = static_cast<Header*>(memory);
        *header = { used_magic, large_class, mapping - header_size };
        return static_cast<char*>(memory) + header_size;
    }
    size_t size_class = class_for(total);
    LibC::LockGuard guard(s_lock);
    if (!s_free_lists[size_class] && !refill(size_class)) {
        errno = ENOMEM;
        return nullptr;
    }
    FreeBlock* block = s_free_lists[size_class];
    if (block->header.magic != free_magic)
        corrupted("corrupted free list", block);
    s_free_lists[size_class] = block->next;
    block->header.magic = used_magic;
    return reinterpret_cast<char*>(block) + header_size;
}

// Says so, if it's to be said: called by each function that gives a block out, so that a stack kept for it starts in
// that function (and not in another it calls). Not inlined: the frame record it makes is where the stack's read from.
[[gnu::noinline]] static void note_allocation(void* pointer, size_t size)
{
    tell_profile(PROFILE_EVENT_KIND_ALLOCATION, pointer, size);
    LibC::LockGuard guard(s_lock);
    LibC::MallocStackLog::record(pointer, __builtin_frame_address(0));
}

static void note_free(void* pointer)
{
    tell_profile(PROFILE_EVENT_KIND_FREE, pointer, 0);
    LibC::LockGuard guard(s_lock);
    LibC::MallocStackLog::forget(pointer);
}

static void release(void* pointer)
{
    auto* header = reinterpret_cast<Header*>(static_cast<char*>(pointer) - header_size);
    if (header->magic == free_magic)
        corrupted("double free", pointer);
    if (header->magic != used_magic)
        corrupted("free of a pointer malloc did not return", pointer);
    if (header->size_class == large_class) {
        munmap(header, header->size + header_size);
        return;
    }
    if (header->size_class >= class_count)
        corrupted("corrupted block header", pointer);
    LibC::LockGuard guard(s_lock);
    // (Again, now that no other thread can be freeing it.)
    if (header->magic != used_magic)
        corrupted("double free", pointer);
    auto* block = reinterpret_cast<FreeBlock*>(header);
    block->header.magic = free_magic;
    block->next = s_free_lists[header->size_class];
    s_free_lists[header->size_class] = block;
}

void* malloc(size_t size)
{
    void* pointer = allocate(size);
    if (pointer && s_logging_stacks)
        note_allocation(pointer, size);
    return pointer;
}

void free(void* pointer)
{
    if (!pointer)
        return;
    if (s_logging_stacks)
        note_free(pointer);
    release(pointer);
}

void __malloc_fork_lock()
{
    s_lock.lock();
}

void __malloc_fork_unlock()
{
    s_lock.unlock();
}

void* calloc(size_t count, size_t size)
{
    size_t total;
    if (__builtin_mul_overflow(count, size, &total)) {
        errno = ENOMEM;
        return nullptr;
    }
    void* pointer = allocate(total);
    if (!pointer)
        return nullptr;
    memset(pointer, 0, total);
    if (s_logging_stacks)
        note_allocation(pointer, total);
    return pointer;
}

void* realloc(void* pointer, size_t size)
{
    if (!pointer) {
        void* made = allocate(size);
        if (made && s_logging_stacks)
            note_allocation(made, size);
        return made;
    }
    if (size == 0) {
        free(pointer);
        return nullptr;
    }
    auto* header = reinterpret_cast<Header*>(static_cast<char*>(pointer) - header_size);
    if (header->magic != used_magic)
        corrupted("realloc of a pointer malloc did not return", pointer);
    if (size <= header->size)
        return pointer;
    void* resized = allocate(size);
    if (!resized)
        return nullptr;
    memcpy(resized, pointer, header->size);
    if (s_logging_stacks) {
        note_free(pointer);
        note_allocation(resized, size);
    }
    release(pointer);
    return resized;
}
}

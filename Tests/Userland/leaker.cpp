/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// leaker [wait] [clean]: what /usr/tests/leaks looks at. A thread leaks, each in a function of its own, a list of three
// 48-byte blocks (the first points to the second, the second to the third), a cycle of two 112-byte blocks, a lone
// 240-byte block and a large block of 20464 bytes; and keeps two blocks, one through a global that points to the start
// of the first, which points to the second, and one through a global that points into its middle. It prints where each
// leaked block is ("list A B C", "cycle A B", "lone A", "large A"), then ends: so no stack or register of it is left
// with a pointer to any of them. With "wait" it then says "ready" and waits for a byte on its input; "clean" leaks
// nothing. Built unoptimized, with its DWARF in a .dSYM beside it, so where each block was asked for is a line of this
// file.

struct Node {
    Node* next;
    char filling[40];
};

static_assert(sizeof(Node) == 48);

namespace {

constexpr size_t cycle_block = 100;
constexpr size_t lone_block = 200;
constexpr size_t large_block = 20000;

bool s_clean = false;

}

// What's kept: they're not leaks.
Node* g_kept;
char* g_inside;

unsigned long long address_of(void const* pointer)
{
    return static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(pointer));
}

// (Not static, and never inlined: the test looks for them by name.)
__attribute__((noinline)) void make_list()
{
    auto* first = static_cast<Node*>(malloc(sizeof(Node)));
    first->next = static_cast<Node*>(malloc(sizeof(Node)));
    first->next->next = static_cast<Node*>(malloc(sizeof(Node)));
    first->next->next->next = nullptr;
    printf("list %#llx %#llx %#llx\n", address_of(first), address_of(first->next), address_of(first->next->next));
}

__attribute__((noinline)) void make_cycle()
{
    auto** first = static_cast<void**>(malloc(cycle_block));
    auto** second = static_cast<void**>(malloc(cycle_block));
    memset(first, 0, cycle_block);
    memset(second, 0, cycle_block);
    *first = second;
    *second = first;
    printf("cycle %#llx %#llx\n", address_of(first), address_of(second));
}

__attribute__((noinline)) void make_lone()
{
    void* lone = malloc(lone_block);
    memset(lone, 0, lone_block);
    printf("lone %#llx\n", address_of(lone));
}

__attribute__((noinline)) void make_large()
{
    void* large = malloc(large_block);
    memset(large, 0, large_block);
    printf("large %#llx\n", address_of(large));
}

__attribute__((noinline)) void keep_some()
{
    g_kept = static_cast<Node*>(malloc(sizeof(Node)));
    g_kept->next = static_cast<Node*>(malloc(sizeof(Node)));
    g_kept->next->next = nullptr;
    g_inside = static_cast<char*>(malloc(lone_block)) + lone_block / 2;
}

void* leak_things(void*)
{
    keep_some();
    if (!s_clean) {
        make_list();
        make_cycle();
        make_lone();
        make_large();
    }
    fflush(stdout);
    return nullptr;
}

int main(int argc, char** argv)
{
    bool wait = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "wait") == 0)
            wait = true;
        else if (strcmp(argv[i], "clean") == 0)
            s_clean = true;
    }
    pthread_t thread;
    if (pthread_create(&thread, nullptr, leak_things, nullptr) != 0 || pthread_join(thread, nullptr) != 0)
        return 1;
    if (wait) {
        printf("ready\n");
        fflush(stdout);
        char byte;
        (void)read(STDIN_FILENO, &byte, 1);
    }
    return 0;
}

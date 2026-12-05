/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <os/signpost.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

// profilee [seconds]: what /usr/tests/profile profiles. It waits for a byte on its input; then marks a "Start" event
// and a "Work" interval with signposts, allocates eight blocks in allocate_here (100 to 107 bytes, and frees the first
// four), and for `seconds` (2) spends nearly all its time in spin_here; while a second thread, "waiter", waits on a
// pipe nothing writes to until the end. Built unoptimized, with its DWARF in a .dSYM beside it, so its functions and
// lines are where the source says.

namespace {

constexpr int usual_seconds = 2;
constexpr int blocks = 8;
constexpr size_t smallest_block = 100;
// Between looks at the clock: long enough that the clock's system call is a small part of the time.
constexpr uint64_t steps_between_looks = 200000;

int s_never[2];

uint64_t milliseconds_now()
{
    timespec now {};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1000000;
}

void* waiter(void*)
{
    pthread_setname_np("waiter");
    char byte;
    (void)read(s_never[0], &byte, 1);
    return nullptr;
}

}

// (Not static, and never inlined: the test looks for them by name.)
__attribute__((noinline)) void spin_here(uint64_t until)
{
    volatile uint64_t sum = 0;
    while (milliseconds_now() < until) {
        for (uint64_t i = 0; i < steps_between_looks; ++i)
            sum = sum + i;
    }
}

__attribute__((noinline)) void* allocate_here(size_t size)
{
    return malloc(size);
}

int main(int argc, char** argv)
{
    int const seconds = argc > 1 ? atoi(argv[1]) : usual_seconds;
    if (pipe(s_never) < 0)
        return 1;
    pthread_t thread;
    if (pthread_create(&thread, nullptr, waiter, nullptr) != 0)
        return 1;
    char go;
    if (read(STDIN_FILENO, &go, 1) != 1)
        return 1;
    os_signpost_event_emit(OS_LOG_DEFAULT, OS_SIGNPOST_ID_EXCLUSIVE, "Start");
    auto const id = os_signpost_id_generate(OS_LOG_DEFAULT);
    os_signpost_interval_begin(OS_LOG_DEFAULT, id, "Work");
    void* kept[blocks];
    for (int i = 0; i < blocks; ++i)
        kept[i] = allocate_here(smallest_block + static_cast<size_t>(i));
    for (int i = 0; i < blocks / 2; ++i)
        free(kept[i]);
    spin_here(milliseconds_now() + static_cast<uint64_t>(seconds) * 1000);
    os_signpost_interval_end(OS_LOG_DEFAULT, id, "Work");
    // The waiter's read ends.
    close(s_never[1]);
    pthread_join(thread, nullptr);
    printf("done\n");
    return 0;
}

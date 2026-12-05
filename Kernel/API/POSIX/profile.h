/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// /dev/profile: what a process does, as it does it. Each open watches one process, from PROFILE_START on: where each of
// its threads is, every so often, running or waiting; the images it runs; its signposts; and, if it was started with
// MallocStackLogging, each block it allocates and frees. `sample` and Profiler read it (Documentation/Profiling.md).
//
// Reading gives a run of records, each starting with a vulture_profile_record and padded to 8 bytes, never one cut in
// two: a read too small for the next says EMSGSIZE. It waits for one, unless the descriptor says not to; after the
// process has ended and the last is read, it's the end of the file.

struct vulture_profile_start {
    int pid;
    unsigned int interval_microseconds; // 0 for the usual, a millisecond.
    unsigned int events; // PROFILE_EVENT_*.
    unsigned int reserved;
};

#define PROFILE_START 0x50520001ul

#define PROFILE_EVENT_SAMPLES 0x1u
#define PROFILE_EVENT_SIGNPOSTS 0x2u
#define PROFILE_EVENT_ALLOCATIONS 0x4u

struct vulture_profile_record {
    unsigned short type; // PROFILE_RECORD_*.
    unsigned short size; // All of it, padding too.
    unsigned int thread;
    unsigned long long time; // Nanoseconds since the machine started.
};

// Where a thread was: `depth` return addresses, the innermost first.
#define PROFILE_RECORD_SAMPLE 1
struct vulture_profile_sample {
    struct vulture_profile_record record;
    unsigned int depth;
    unsigned int flags; // PROFILE_SAMPLE_*.
    // Followed by the addresses, each 8 bytes.
};
#define PROFILE_SAMPLE_RUNNING 0x1u

// The program, or its dynamic linker: where it was put, by how far it was moved from its file's addresses.
#define PROFILE_RECORD_IMAGE 2
struct vulture_profile_image {
    struct vulture_profile_record record;
    unsigned long long bias;
    unsigned int kind; // PROFILE_IMAGE_*.
    unsigned int path_length; // With its terminating zero.
    // Followed by the path.
};
#define PROFILE_IMAGE_PROGRAM 0
#define PROFILE_IMAGE_LINKER 1

// A library's code, mapped from its file: [start, end) is the file from `offset` on.
#define PROFILE_RECORD_MAPPING 3
struct vulture_profile_mapping {
    struct vulture_profile_record record;
    unsigned long long start;
    unsigned long long end;
    unsigned long long offset;
    unsigned int path_length; // With its terminating zero.
    unsigned int reserved;
    // Followed by the path.
};

// os_signpost: an event, or the start or end of an interval, with the name it was given.
#define PROFILE_RECORD_SIGNPOST 4
struct vulture_profile_signpost {
    struct vulture_profile_record record;
    unsigned long long id;
    unsigned int kind; // PROFILE_SIGNPOST_*.
    unsigned int name_length; // With its terminating zero.
    // Followed by the name.
};
#define PROFILE_SIGNPOST_EVENT 0
#define PROFILE_SIGNPOST_BEGIN 1
#define PROFILE_SIGNPOST_END 2

// A block allocated, and where from (the innermost first; the allocator's own frames left off).
#define PROFILE_RECORD_ALLOCATION 5
struct vulture_profile_allocation {
    struct vulture_profile_record record;
    unsigned long long address;
    unsigned long long size;
    unsigned int depth;
    unsigned int reserved;
    // Followed by the addresses, each 8 bytes.
};

#define PROFILE_RECORD_FREE 6
struct vulture_profile_free {
    struct vulture_profile_record record;
    unsigned long long address;
};

// A thread's name, the first time it's in a record, and when it's changed.
#define PROFILE_RECORD_THREAD 7
struct vulture_profile_thread {
    struct vulture_profile_record record;
    unsigned int name_length; // With its terminating zero.
    unsigned int reserved;
    // Followed by the name.
};

// The process ended. Its records stop here.
#define PROFILE_RECORD_EXIT 8
struct vulture_profile_exit {
    struct vulture_profile_record record;
    int status; // As waitpid() says it.
    unsigned int reserved;
};

// Records the reader was too slow for: this many were dropped here.
#define PROFILE_RECORD_LOST 9
struct vulture_profile_lost {
    struct vulture_profile_record record;
    unsigned long long count;
};

// The process, by name and path: at the start, and after each exec.
#define PROFILE_RECORD_PROCESS 10
struct vulture_profile_process {
    struct vulture_profile_record record;
    int pid;
    int parent;
    unsigned int path_length; // With its terminating zero.
    unsigned int reserved;
    // Followed by the path.
};

// profile_event(kind, id, name, name_length, size): what a program says of itself, for whoever is profiling it. Without
// anyone, it's nothing (ENOENT, so a program can stop asking).
#define PROFILE_EVENT_KIND_SIGNPOST_EVENT 0
#define PROFILE_EVENT_KIND_SIGNPOST_BEGIN 1
#define PROFILE_EVENT_KIND_SIGNPOST_END 2
#define PROFILE_EVENT_KIND_ALLOCATION 3 // id is the address; size, its size.
#define PROFILE_EVENT_KIND_FREE 4 // id is the address.

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/Optional.h>
#include <LibBase/String.h>
#include <LibBase/Vector.h>
#include <LibDebug/Profile.h>
#include <LibDebug/SampleReport.h>

// What Profiler shows of a profile, as Instruments shows it: the time profile's call tree and its heaviest stack, a
// flame graph, the signposts' intervals, the allocations' statistics, and how busy the process was and how much it
// held over time (Documentation/Profiling.md).

namespace Debug {

struct CallTreeNode {
    enum class Kind : u8 {
        Process,
        Thread,
        Function,
    };
    Kind kind { Kind::Function };
    // "spin_here"; "profilee (42)"; "Main Thread  0x2a".
    String name;
    // The image's name and path, and where in the source the first address seen was.
    String image;
    String image_path;
    String file;
    u32 line { 0 };
    u64 address { 0 };
    // Samples that went through it, and that had it on top.
    u64 weight { 0 };
    u64 self_weight { 0 };
    Optional<size_t> parent;
    // The heaviest first.
    Vector<size_t> children;
    size_t depth { 0 };
};

struct CallTree {
    // The first is the process.
    Vector<CallTreeNode> nodes;
};

struct CallTreeOptions {
    // A node for each thread under the process.
    bool separate_by_thread { true };
    // From what was running out to where it began.
    bool invert { false };
    // Leaves out the system's own code, as if its callers had done what it did.
    bool hide_system_libraries { false };
};

// From the samples of threads that were running (what a time profile weighs), each named by `symbolize`.
ErrorOr<CallTree> build_call_tree(Profile const&, SampleSymbolizer const&, CallTreeOptions = {});

// The heaviest stack through `node`: what's above it, it, and the heaviest way down from it; the innermost first, as
// Instruments' inspector lists it.
Vector<size_t> heaviest_stack(CallTree const&, size_t node);

// A box in a flame graph: a node, how deep it is under the one the graph starts from, and where it starts and how wide
// it is, as parts of the whole.
struct FlameBox {
    size_t node { 0 };
    size_t depth { 0 };
    double start { 0 };
    double width { 0 };
};
ErrorOr<Vector<FlameBox>> flame_graph(CallTree const&, size_t root);

// A signpost interval, from its begin to its end (the same id and name), or an event on its own.
struct SignpostInterval {
    String name;
    u64 id { 0 };
    u32 thread { 0 };
    u64 start { 0 };
    // None if it hadn't ended.
    Optional<u64> end;
    bool is_event { false };
};
ErrorOr<Vector<SignpostInterval>> signpost_intervals(Profile const&);

// A row of the allocations' statistics: "All Heap Allocations", then "Malloc 48 Bytes" and so on by size, the most
// bytes still held first.
struct AllocationStatistics {
    String category;
    u64 persistent_bytes { 0 };
    u64 persistent { 0 };
    u64 transient { 0 };
    u64 total_bytes { 0 };
    u64 total { 0 };
};
ErrorOr<Vector<AllocationStatistics>> allocation_statistics(Profile const&);

// For a track: in each of `buckets` equal parts of [start, end), the share of one processor the process's threads ran
// for (each running sample being `interval` long), and the bytes it held at the part's end.
Vector<float> processor_usage(Profile const&, u64 start, u64 end, size_t buckets, u64 interval);
Vector<u64> bytes_held(Profile const&, u64 start, u64 end, size_t buckets);

// "2.00 s", "987.00 ms", "250.00 µs": a weight, as Instruments says it.
ErrorOr<String> format_weight(u64 nanoseconds);
// "98.7%".
ErrorOr<String> format_percent(u64 part, u64 whole);
// "112 Bytes", "1.25 KiB", "2.00 MiB": memory, as Allocations says it.
ErrorOr<String> format_allocation_bytes(u64 bytes);
// "00:01.250": a time from the start of a recording, as the ruler and the lists say it.
ErrorOr<String> format_recording_time(u64 nanoseconds);

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <Kernel/Arch/TrapFrame.h>
#include <Kernel/Locking/SpinLock.h>
#include <Kernel/Locking/WaitQueue.h>
#include <LibBase/Error.h>
#include <LibBase/RefPtr.h>
#include <LibBase/Span.h>
#include <LibBase/StringView.h>
#include <LibBase/Types.h>

// A process, watched: what /dev/profile reads (Kernel/API/POSIX/profile.h, Documentation/Profiling.md). The profile is
// the process's while it runs and the reader's until it's read; the records are in a ring, and what a slow reader
// misses is counted, not waited for.

namespace Kernel {

class AddressSpace;
class IOBuffer;
class Process;
class Thread;

class Profile final : public RefCounted<Profile> {
public:
    static ErrorOr<NonnullRefPtr<Profile>> create(u32 interval_microseconds, u32 events);
    ~Profile();

    [[nodiscard]] bool wants(u32 event) const { return m_events & event; }
    // Ticks between samples.
    [[nodiscard]] u64 interval() const { return m_interval; }

    // Where `thread` is: from its own trap frame on its way back to user mode (running), or for one that isn't
    // running, from the registers it left, through its address space.
    void record_running_thread(Thread&, TrapFrame const&);
    // False if it ran while being looked at: nothing's recorded then.
    bool record_waiting_thread(Thread&, AddressSpace&);

    void record_process(i32 pid, i32 parent, StringView path);
    void record_image(u32 kind, FlatPtr bias, StringView path);
    void record_mapping(FlatPtr start, FlatPtr end, u64 offset, StringView path);
    void record_signpost(Thread&, u32 kind, u64 id, StringView name);
    void record_allocation(Thread&, TrapFrame const&, u64 address, u64 size);
    void record_free(Thread&, u64 address);
    // The process ended; nothing's recorded after this.
    void finish(int status);

    [[nodiscard]] bool is_finished() const;

    // For the reader: whole records, as many as fit, waiting for one; EMSGSIZE if not even the next fits, and 0 once
    // the process has ended and they've all been read.
    [[nodiscard]] bool can_read() const;
    ErrorOr<size_t> read(size_t count, IOBuffer const&);

private:
    Profile(u32 interval_microseconds, u32 events, u8* buffer);

    void append(u16 type, u32 thread, void* fixed, size_t fixed_size, ReadonlyBytes tail = {});
    void record_thread_if_new(Thread&);
    void copy_in(u64 position, ReadonlyBytes);
    void copy_out(u64 position, Bytes) const;

    u32 m_events { 0 };
    u64 m_interval { 0 };
    u8* m_buffer { nullptr };
    mutable SpinLock m_lock;
    u64 m_read { 0 };
    u64 m_written { 0 };
    u64 m_lost { 0 };
    bool m_finished { false };
    // The threads named so far.
    u64 m_named_threads[64] {};
    size_t m_named_count { 0 };
    WaitQueue m_readers;
};

namespace Profiles {

ErrorOr<void> create_device();
// Samples whatever runs on this processor every so often, while it's profiled. From the scheduler, on a switch.
void sample_on_this_processor(Process&);

}

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/errno.h>
#include <Kernel/API/POSIX/profile.h>
#include <Kernel/Arch/CPU.h>
#include <Kernel/Debug/Profiles.h>
#include <Kernel/FileSystem/DevFS.h>
#include <Kernel/FileSystem/IOBuffer.h>
#include <Kernel/FileSystem/Poll.h>
#include <Kernel/Memory/AddressSpace.h>
#include <Kernel/Memory/Heap.h>
#include <Kernel/Memory/UserAccess.h>
#include <Kernel/Tasks/Process.h>
#include <Kernel/Tasks/Processor.h>
#include <Kernel/Tasks/Thread.h>
#include <Kernel/Time/Time.h>
#include <LibBase/New.h>
#include <LibBase/Optional.h>

// Two ways a thread is seen. One that's running is interrupted: each processor's sample timer, armed while a profiled
// process runs there, marks the thread, and on its way back to user mode it says where it is (Process's
// do_work_before_user), where its own stack can be read. One that isn't running left its registers at the top of its
// kernel stack; the sampler, a kernel thread, reads where they say through its address space, and keeps what it read
// only if the thread didn't run meanwhile.

namespace Kernel {

namespace {

// What's kept for a reader: whole records, the oldest first.
constexpr size_t ring_size = 1 * MiB;
constexpr u32 usual_interval_microseconds = 1000;
constexpr u32 shortest_interval_microseconds = 100;
constexpr u32 longest_interval_microseconds = 1'000'000;
constexpr size_t deepest_stack = 128;
constexpr size_t longest_name = 256;
constexpr size_t longest_path = 1024;
constexpr size_t record_alignment = 8;
// The most a read takes at once.
constexpr size_t most_at_once = 64 * KiB;
// What the top two bytes of a return address are not, when it's signed (AArch64's pointer authentication).
constexpr FlatPtr address_bits = 0x0000'ffff'ffff'ffff;
constexpr u32 known_events = PROFILE_EVENT_SAMPLES | PROFILE_EVENT_SIGNPOSTS | PROFILE_EVENT_ALLOCATIONS;

size_t padded(size_t size)
{
    return (size + record_alignment - 1) & ~(record_alignment - 1);
}

u32 thread_id(Thread const& thread)
{
    return static_cast<u32>(thread.id());
}

// A name or a path, cut to `longest`, with its terminating zero.
struct Text {
    u8 bytes[longest_path + 1] {};
    size_t length { 0 };

    Text(StringView text, size_t longest)
        : length(min(text.length(), longest))
    {
        __builtin_memcpy(bytes, text.characters_without_null_termination(), length);
    }

    [[nodiscard]] ReadonlyBytes with_zero() const { return { bytes, length + 1 }; }
};

// A stack, by its frame pointers: `read` gets one record of them, or says it can't.
template<typename ReadFrame>
size_t walk_stack(FlatPtr pc, FlatPtr fp, u64* frames, ReadFrame read)
{
    size_t depth = 0;
    frames[depth++] = pc & address_bits;
    while (depth < deepest_stack && fp) {
        Arch::StackFrame record {};
        if (!read(fp, record) || (record.return_address & address_bits) == 0)
            break;
        frames[depth++] = record.return_address & address_bits;
        if (record.previous_frame_pointer <= fp)
            break;
        fp = record.previous_frame_pointer;
    }
    return depth;
}

size_t walk_own_stack(TrapFrame const& frame, u64* frames)
{
    return walk_stack(frame.program_counter(), frame.frame_pointer(), frames, [](FlatPtr at, Arch::StackFrame& record) {
        auto read = copy_from_user<Arch::StackFrame>(at);
        if (read.is_error())
            return false;
        record = read.value();
        return true;
    });
}

ReadonlyBytes frames_of(u64 const* frames, size_t depth)
{
    return { reinterpret_cast<u8 const*>(frames), depth * sizeof(u64) };
}

}

ErrorOr<NonnullRefPtr<Profile>> Profile::create(u32 interval_microseconds, u32 events)
{
    if (interval_microseconds == 0)
        interval_microseconds = usual_interval_microseconds;
    if (interval_microseconds < shortest_interval_microseconds || interval_microseconds > longest_interval_microseconds)
        return Error::from_errno(EINVAL);
    if (events == 0 || (events & ~known_events))
        return Error::from_errno(EINVAL);
    auto* buffer = static_cast<u8*>(kmalloc(ring_size));
    if (!buffer)
        return Error::from_errno(ENOMEM);
    auto* profile = new (Base::nothrow) Profile(interval_microseconds, events, buffer);
    if (!profile) {
        kfree(buffer);
        return Error::from_errno(ENOMEM);
    }
    return adopt_ref(*profile);
}

Profile::Profile(u32 interval_microseconds, u32 events, u8* buffer)
    : m_events(events)
    , m_interval(Time::ticks_from_microseconds(interval_microseconds))
    , m_buffer(buffer)
{
}

Profile::~Profile()
{
    kfree(m_buffer);
}

void Profile::copy_in(u64 position, ReadonlyBytes bytes)
{
    for (size_t i = 0; i < bytes.size(); ++i)
        m_buffer[(position + i) % ring_size] = bytes[i];
}

void Profile::copy_out(u64 position, Bytes bytes) const
{
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = m_buffer[(position + i) % ring_size];
}

void Profile::append(u16 type, u32 thread, void* fixed, size_t fixed_size, ReadonlyBytes tail)
{
    size_t const size = padded(fixed_size + tail.size());
    auto* header = static_cast<vulture_profile_record*>(fixed);
    header->type = type;
    header->size = static_cast<u16>(size);
    header->thread = thread;
    header->time = Time::nanoseconds_from_ticks(Time::now());
    static constexpr u8 zeros[record_alignment] {};
    {
        SpinLockGuard guard(m_lock);
        if (m_finished)
            return;
        // What was dropped goes first, so a reader knows where.
        if (m_lost) {
            vulture_profile_lost lost {};
            lost.record = { PROFILE_RECORD_LOST, sizeof(lost), 0, header->time };
            lost.count = m_lost;
            if (ring_size - (m_written - m_read) < sizeof(lost) + size) {
                ++m_lost;
                return;
            }
            copy_in(m_written, { reinterpret_cast<u8 const*>(&lost), sizeof(lost) });
            m_written += sizeof(lost);
            m_lost = 0;
        }
        if (ring_size - (m_written - m_read) < size) {
            ++m_lost;
            return;
        }
        copy_in(m_written, { static_cast<u8 const*>(fixed), fixed_size });
        copy_in(m_written + fixed_size, tail);
        copy_in(m_written + fixed_size + tail.size(), { zeros, size - fixed_size - tail.size() });
        m_written += size;
    }
    m_readers.wake_all();
    notify_pollers();
}

void Profile::record_thread_if_new(Thread& thread)
{
    u64 const id = thread.id();
    {
        SpinLockGuard guard(m_lock);
        for (size_t i = 0; i < m_named_count; ++i) {
            if (m_named_threads[i] == id)
                return;
        }
        // Past as many as are kept, a thread's named each time: that's more records, not wrong ones.
        if (m_named_count < array_size(m_named_threads))
            m_named_threads[m_named_count++] = id;
    }
    Text const name(thread.name(), longest_name);
    vulture_profile_thread record {};
    record.name_length = static_cast<u32>(name.length + 1);
    append(PROFILE_RECORD_THREAD, thread_id(thread), &record, sizeof(record), name.with_zero());
}

void Profile::record_running_thread(Thread& thread, TrapFrame const& frame)
{
    u64 frames[deepest_stack];
    size_t const depth = walk_own_stack(frame, frames);
    record_thread_if_new(thread);
    vulture_profile_sample sample {};
    sample.depth = static_cast<u32>(depth);
    sample.flags = PROFILE_SAMPLE_RUNNING;
    append(PROFILE_RECORD_SAMPLE, thread_id(thread), &sample, sizeof(sample), frames_of(frames, depth));
}

bool Profile::record_waiting_thread(Thread& thread, AddressSpace& space)
{
    auto const state = thread.state();
    if (state != Thread::State::Blocked && state != Thread::State::Runnable)
        return false;
    u64 const switches = thread.switch_count();
    auto const& frame = thread.user_trap_frame();
    FlatPtr const pc = frame.program_counter();
    FlatPtr const fp = frame.frame_pointer();
    u64 frames[deepest_stack];
    size_t const depth = walk_stack(pc, fp, frames, [&](FlatPtr at, Arch::StackFrame& record) {
        return !space.debugger_read(at, { reinterpret_cast<u8*>(&record), sizeof(record) }).is_error();
    });
    // It ran: what was read may be from before and after.
    if (thread.switch_count() != switches || thread.state() == Thread::State::Running)
        return false;
    record_thread_if_new(thread);
    vulture_profile_sample sample {};
    sample.depth = static_cast<u32>(depth);
    append(PROFILE_RECORD_SAMPLE, thread_id(thread), &sample, sizeof(sample), frames_of(frames, depth));
    return true;
}

void Profile::record_process(i32 pid, i32 parent, StringView path)
{
    Text const named(path, longest_path);
    vulture_profile_process record {};
    record.pid = pid;
    record.parent = parent;
    record.path_length = static_cast<u32>(named.length + 1);
    append(PROFILE_RECORD_PROCESS, 0, &record, sizeof(record), named.with_zero());
}

void Profile::record_image(u32 kind, FlatPtr bias, StringView path)
{
    Text const named(path, longest_path);
    vulture_profile_image record {};
    record.bias = bias;
    record.kind = kind;
    record.path_length = static_cast<u32>(named.length + 1);
    append(PROFILE_RECORD_IMAGE, 0, &record, sizeof(record), named.with_zero());
}

void Profile::record_mapping(FlatPtr start, FlatPtr end, u64 offset, StringView path)
{
    Text const named(path, longest_path);
    vulture_profile_mapping record {};
    record.start = start;
    record.end = end;
    record.offset = offset;
    record.path_length = static_cast<u32>(named.length + 1);
    append(PROFILE_RECORD_MAPPING, 0, &record, sizeof(record), named.with_zero());
}

void Profile::record_signpost(Thread& thread, u32 kind, u64 id, StringView name)
{
    Text const named(name, longest_name);
    vulture_profile_signpost record {};
    record.id = id;
    record.kind = kind;
    record.name_length = static_cast<u32>(named.length + 1);
    record_thread_if_new(thread);
    append(PROFILE_RECORD_SIGNPOST, thread_id(thread), &record, sizeof(record), named.with_zero());
}

void Profile::record_allocation(Thread& thread, TrapFrame const& frame, u64 address, u64 size)
{
    u64 frames[deepest_stack];
    size_t const depth = walk_own_stack(frame, frames);
    vulture_profile_allocation record {};
    record.address = address;
    record.size = size;
    record.depth = static_cast<u32>(depth);
    record_thread_if_new(thread);
    append(PROFILE_RECORD_ALLOCATION, thread_id(thread), &record, sizeof(record), frames_of(frames, depth));
}

void Profile::record_free(Thread& thread, u64 address)
{
    vulture_profile_free record {};
    record.address = address;
    append(PROFILE_RECORD_FREE, thread_id(thread), &record, sizeof(record));
}

void Profile::finish(int status)
{
    vulture_profile_exit record {};
    record.status = status;
    append(PROFILE_RECORD_EXIT, 0, &record, sizeof(record));
    {
        SpinLockGuard guard(m_lock);
        m_finished = true;
    }
    m_readers.wake_all();
    notify_pollers();
}

bool Profile::is_finished() const
{
    SpinLockGuard guard(m_lock);
    return m_finished;
}

bool Profile::can_read() const
{
    SpinLockGuard guard(m_lock);
    return m_written != m_read || m_finished;
}

ErrorOr<size_t> Profile::read(size_t count, IOBuffer const& buffer)
{
    size_t const room = min(count, most_at_once);
    auto* bytes = static_cast<u8*>(kmalloc(room));
    if (!bytes)
        return Error::from_errno(ENOMEM);
    for (;;) {
        size_t filled = 0;
        bool too_small = false;
        bool ended = false;
        {
            SpinLockGuard guard(m_lock);
            while (m_read < m_written) {
                vulture_profile_record header {};
                copy_out(m_read, { reinterpret_cast<u8*>(&header), sizeof(header) });
                if (filled + header.size > room) {
                    too_small = filled == 0;
                    break;
                }
                copy_out(m_read, { bytes + filled, header.size });
                m_read += header.size;
                filled += header.size;
            }
            ended = m_finished && m_read == m_written;
        }
        if (too_small) {
            kfree(bytes);
            return Error::from_errno(EMSGSIZE);
        }
        // Records; or, once it's ended and they're all read, the end of the file.
        if (filled || ended) {
            auto written = filled ? buffer.write(0, { bytes, filled }) : ErrorOr<void> {};
            kfree(bytes);
            TRY(written);
            return filled;
        }
        if (!m_readers.wait_until_interruptible([this] { return can_read(); })) {
            kfree(bytes);
            return Error::from_errno(EINTR);
        }
    }
}

namespace Profiles {

namespace {

// The processes being profiled, for the sampler.
constexpr size_t most_profiled = 16;
// The threads of one looked at each time.
constexpr size_t most_threads = 64;

struct Watched {
    RefPtr<Process> process;
    RefPtr<Profile> profile;
};

SpinLock s_lock;
Watched s_watched[most_profiled];
WaitQueue s_sampler_wakeup;

// A process still going, to look at.
bool anything_to_sample()
{
    SpinLockGuard guard(s_lock);
    for (auto const& watched : s_watched) {
        if (watched.profile && !watched.profile->is_finished())
            return true;
    }
    return false;
}

ErrorOr<void> watch(Process& process, Profile& profile)
{
    {
        SpinLockGuard guard(s_lock);
        Watched* free = nullptr;
        for (auto& watched : s_watched) {
            if (!watched.profile) {
                free = &watched;
                break;
            }
        }
        if (!free)
            return Error::from_errno(EAGAIN);
        free->process = process;
        free->profile = profile;
    }
    s_sampler_wakeup.wake_all();
    return {};
}

void unwatch(Profile const& profile)
{
    RefPtr<Process> process;
    RefPtr<Profile> dropped;
    {
        SpinLockGuard guard(s_lock);
        for (auto& watched : s_watched) {
            if (watched.profile.ptr() != &profile)
                continue;
            process = move(watched.process);
            dropped = move(watched.profile);
        }
    }
    // (Outside the lock: a process's last reference frees it.)
    if (process)
        process->stop_profile(profile);
}

// Those of the process that aren't running.
void sample_waiting_threads(Process& process, Profile& profile)
{
    if (process.is_zombie() || !profile.wants(PROFILE_EVENT_SAMPLES))
        return;
    auto space = process.address_space_reference();
    if (!space)
        return;
    RefPtr<Thread> threads[most_threads];
    size_t const count = process.snapshot_threads({ threads, most_threads });
    for (size_t i = 0; i < count; ++i)
        (void)profile.record_waiting_thread(*threads[i], *space);
}

// Every interval, while there's something to look at; and waiting, not sleeping, while there isn't, so a new profile
// is looked at from its start.
[[noreturn]] void sampler_main()
{
    for (;;) {
        s_sampler_wakeup.wait_until([] { return anything_to_sample(); });
        Watched watched[most_profiled];
        {
            SpinLockGuard guard(s_lock);
            for (size_t i = 0; i < most_profiled; ++i)
                watched[i] = s_watched[i];
        }
        Optional<u64> shortest;
        for (auto& one : watched) {
            if (!one.profile || one.profile->is_finished())
                continue;
            sample_waiting_threads(*one.process, *one.profile);
            shortest = min(shortest.value_or(one.profile->interval()), one.profile->interval());
        }
        if (shortest.has_value())
            (void)Thread::sleep_until(Time::now() + shortest.value());
    }
}

void on_sample_timer(Timer& timer)
{
    auto& processor = Processor::current();
    auto* thread = processor.current_thread();
    auto* process = thread ? thread->process() : nullptr;
    if (!process || !process->is_profiled())
        return;
    thread->mark_sample_due();
    processor.timer_queue().add(timer, Time::now() + process->profile_interval(), on_sample_timer);
}

// On each processor: if what's running there is now profiled, its sample timer starts. (A thread that has a processor
// to itself isn't switched to again, which is when the timer otherwise starts.)
void start_timer_if_profiled(void*)
{
    auto* thread = Processor::current().current_thread();
    auto* process = thread ? thread->process() : nullptr;
    if (process && process->is_profiled())
        sample_on_this_processor(*process);
}

// /dev/profile, opened: one process's profile, from PROFILE_START.
class Stream final : public Device {
public:
    Stream()
        : Device(InodeType::CharacterDevice, 0444, device_number(37, 1))
    {
    }

    ~Stream() override
    {
        if (m_profile)
            unwatch(*m_profile);
    }

    [[nodiscard]] bool can_read() const override { return m_profile && m_profile->can_read(); }

    ErrorOr<size_t> read(u64, size_t count, IOBuffer const& buffer) override
    {
        if (!m_profile)
            return Error::from_errno(EINVAL);
        return m_profile->read(count, buffer);
    }

    ErrorOr<size_t> write(u64, size_t, IOBuffer const&) override { return Error::from_errno(EBADF); }

    ErrorOr<FlatPtr> ioctl(FileDescription&, unsigned request, FlatPtr argument) override
    {
        if (request != PROFILE_START)
            return Error::from_errno(ENOTTY);
        if (m_profile)
            return Error::from_errno(EBUSY);
        auto const start = TRY(copy_from_user<vulture_profile_start>(argument));
        auto target = Process::from_pid(start.pid);
        if (!target || target->is_zombie())
            return Error::from_errno(ESRCH);
        auto* process = Process::current();
        if (!process || !process->may_examine(*target))
            return Error::from_errno(EPERM);
        auto profile = TRY(Profile::create(start.interval_microseconds, start.events));
        TRY(watch(*target, *profile));
        if (auto started = target->start_profile(*profile); started.is_error()) {
            unwatch(*profile);
            return started.release_error();
        }
        m_profile = move(profile);
        Processor::call_on_all(start_timer_if_profiled, nullptr);
        notify_pollers();
        return 0;
    }

private:
    RefPtr<Profile> m_profile;
};

class Control final : public Device {
public:
    Control()
        : Device(InodeType::CharacterDevice, 0444, device_number(37, 0))
    {
    }

    ErrorOr<size_t> read(u64, size_t, IOBuffer const&) override { return Error::from_errno(EINVAL); }
    ErrorOr<size_t> write(u64, size_t, IOBuffer const&) override { return Error::from_errno(EBADF); }

    ErrorOr<NonnullRefPtr<Inode>> open_inode(int) override
    {
        auto* stream = new (Base::nothrow) Stream;
        if (!stream)
            return Error::from_errno(ENOMEM);
        return adopt_ref(*static_cast<Inode*>(stream));
    }
};

}

ErrorOr<void> create_device()
{
    auto sampler = TRY(Thread::create("sampler"_sv, [](void*) { sampler_main(); }, nullptr, { .qos = QoS::UserInteractive }));
    sampler->start();
    auto* device = new (Base::nothrow) Control;
    if (!device)
        return Error::from_errno(ENOMEM);
    return DevFS::the().add_device("profile"_sv, adopt_ref(*static_cast<Inode*>(device)));
}

void sample_on_this_processor(Process& process)
{
    auto& processor = Processor::current();
    auto& timer = processor.sample_timer();
    if (timer.is_pending())
        return;
    processor.timer_queue().add(timer, Time::now() + process.profile_interval(), on_sample_timer);
}

}

}

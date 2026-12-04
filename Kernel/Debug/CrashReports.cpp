/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/errno.h>
#include <Kernel/Debug/CrashReports.h>
#include <Kernel/FileSystem/DevFS.h>
#include <Kernel/FileSystem/Poll.h>
#include <Kernel/Locking/SpinLock.h>
#include <Kernel/Locking/WaitQueue.h>
#include <Kernel/Memory/Heap.h>
#include <Kernel/Tasks/Process.h>
#include <LibBase/Atomic.h>
#include <LibBase/New.h>

namespace Kernel::CrashReports {

namespace {

struct Report {
    u64 id { 0 };
    u32 uid { 0 };
    char* text { nullptr };
    size_t length { 0 };
};

constexpr size_t kept = 16;
// The most of them one person's crashes may take: crashing over and over pushes out only their own, past this.
constexpr size_t kept_for_one = kept / 2;
Report s_reports[kept];
SpinLock s_lock;
WaitQueue s_waiters;
// The id the next one gets. Ids start at 1.
Atomic<u64> s_next_id { 1 };

// With s_lock held: the oldest report from `next` on that `uid` may read (root, any).
Report const* oldest_visible(u32 uid, u64 next)
{
    Report const* oldest = nullptr;
    for (auto const& report : s_reports) {
        if (!report.text || report.id < next || (uid != 0 && report.uid != uid))
            continue;
        if (!oldest || report.id < oldest->id)
            oldest = &report;
    }
    return oldest;
}

// With s_lock held: where a report of `uid`'s goes. An empty slot; or, when they have their share already, their
// oldest; or else the oldest of all.
Report& slot_for(u32 uid)
{
    size_t theirs = 0;
    Report* their_oldest = nullptr;
    Report* oldest = nullptr;
    for (auto& report : s_reports) {
        if (!report.text)
            return report;
        if (!oldest || report.id < oldest->id)
            oldest = &report;
        if (report.uid != uid)
            continue;
        ++theirs;
        if (!their_oldest || report.id < their_oldest->id)
            their_oldest = &report;
    }
    return theirs >= kept_for_one ? *their_oldest : *oldest;
}

class Reader final : public Device {
public:
    // Root reads everyone's.
    Reader(u32 uid, u64 next)
        : Device(InodeType::CharacterDevice, 0444, device_number(36, 1))
        , m_uid(uid)
        , m_next(next)
    {
    }

    // One of its own to read (someone else's isn't).
    [[nodiscard]] bool can_read() const override
    {
        SpinLockGuard guard(s_lock);
        return oldest_visible(m_uid, m_next.load()) != nullptr;
    }

    // One report a read, whole: `count` must have room for it. Waits for one.
    ErrorOr<size_t> read(u64, size_t count, IOBuffer const& buffer) override
    {
        auto* copy = static_cast<char*>(kmalloc(largest));
        if (!copy)
            return Error::from_errno(ENOMEM);
        for (;;) {
            size_t length = 0;
            bool too_big = false;
            {
                SpinLockGuard guard(s_lock);
                auto const* found = oldest_visible(m_uid, m_next.load());
                if (found && found->length > count) {
                    too_big = true;
                } else if (found) {
                    __builtin_memcpy(copy, found->text, found->length);
                    length = found->length;
                    m_next.store(found->id + 1);
                }
            }
            if (too_big) {
                kfree(copy);
                return Error::from_errno(EMSGSIZE);
            }
            if (length) {
                auto written = buffer.write(0, { reinterpret_cast<u8 const*>(copy), length });
                kfree(copy);
                TRY(written);
                return length;
            }
            if (!s_waiters.wait_until_interruptible([this] { return can_read(); })) {
                kfree(copy);
                return Error::from_errno(EINTR);
            }
        }
    }

    ErrorOr<size_t> write(u64, size_t, IOBuffer const&) override { return Error::from_errno(EBADF); }

private:
    u32 m_uid;
    Atomic<u64> m_next;
};

// /dev/crashreports: each open's a reader of its own, from the next crash on.
class Control final : public Device {
public:
    Control()
        : Device(InodeType::CharacterDevice, 0444, device_number(36, 0))
    {
    }

    ErrorOr<size_t> read(u64, size_t, IOBuffer const&) override { return Error::from_errno(EINVAL); }
    ErrorOr<size_t> write(u64, size_t, IOBuffer const&) override { return Error::from_errno(EBADF); }

    ErrorOr<NonnullRefPtr<Inode>> open_inode(int) override
    {
        auto* process = Process::current();
        u32 const uid = process ? process->credentials().euid : 0;
        auto* reader = new (Base::nothrow) Reader(uid, s_next_id.load());
        if (!reader)
            return Error::from_errno(ENOMEM);
        return adopt_ref(*static_cast<Inode*>(reader));
    }
};

}

ErrorOr<void> create_device()
{
    auto* device = new (Base::nothrow) Control;
    if (!device)
        return Error::from_errno(ENOMEM);
    return DevFS::the().add_device("crashreports"_sv, adopt_ref(*static_cast<Inode*>(device)));
}

void add(u32 uid, StringView text)
{
    size_t const length = min(text.length(), largest);
    if (length == 0)
        return;
    auto* copy = static_cast<char*>(kmalloc(length));
    if (!copy)
        return;
    __builtin_memcpy(copy, text.characters_without_null_termination(), length);
    char* evicted = nullptr;
    {
        SpinLockGuard guard(s_lock);
        u64 const id = s_next_id.load();
        auto& slot = slot_for(uid);
        evicted = slot.text;
        slot = { id, uid, copy, length };
        s_next_id.store(id + 1);
    }
    kfree(evicted);
    s_waiters.wake_all();
    notify_pollers();
}

}

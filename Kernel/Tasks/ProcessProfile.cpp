/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/errno.h>
#include <Kernel/API/POSIX/profile.h>
#include <Kernel/Debug/Profiles.h>
#include <Kernel/Memory/UserAccess.h>
#include <Kernel/Tasks/Process.h>

// A process, profiled (Debug/Profiles.h): who may, what it says when it starts and when it ends, and what a program
// says of itself (profile_event).

namespace Kernel {

namespace {

// The most of a signpost's name that's kept.
constexpr size_t longest_signpost_name = 256;

}

size_t Process::snapshot_threads(Span<RefPtr<Thread>> threads)
{
    SpinLockGuard guard(m_threads_lock);
    size_t count = 0;
    for (auto& thread : m_threads) {
        if (count == threads.size())
            break;
        threads[count++] = thread;
    }
    return count;
}

bool Process::may_examine(Process const& target) const
{
    if (m_sandbox || target.m_deny_attach.load())
        return false;
    if (m_credentials.is_superuser())
        return true;
    auto const& theirs = target.credentials();
    // Its own; and nothing that has more rights than whoever started it.
    return m_credentials.euid == theirs.euid && theirs.uid == theirs.euid && theirs.gid == theirs.egid;
}

RefPtr<Profile> Process::profile()
{
    SpinLockGuard guard(m_profile_lock);
    return m_profile;
}

ErrorOr<void> Process::start_profile(Profile& profile)
{
    {
        SpinLockGuard guard(m_profile_lock);
        if (m_profile)
            return Error::from_errno(EBUSY);
        m_profile = profile;
    }
    m_profile_interval.store(profile.interval(), MemoryOrder::Relaxed);
    record_profile_start(profile);
    m_profiled.store(true, MemoryOrder::Release);
    return {};
}

void Process::stop_profile(Profile const& profile)
{
    RefPtr<Profile> dropped;
    SpinLockGuard guard(m_profile_lock);
    if (m_profile.ptr() != &profile)
        return;
    m_profiled.store(false, MemoryOrder::Release);
    dropped = move(m_profile);
}

// Which program this is, and where its code is: at the start, and after each exec.
void Process::record_profile_start(Profile& profile)
{
    profile.record_process(m_pid, parent_pid(), m_executable_path.view());
    profile.record_image(PROFILE_IMAGE_PROGRAM, m_executable_bias, m_executable_path.view());
    if (!m_interpreter_path.is_empty())
        profile.record_image(PROFILE_IMAGE_LINKER, m_interpreter_bias, m_interpreter_path.view());
    auto space = address_space_reference();
    if (!space)
        return;
    auto mappings = space->describe_code();
    if (mappings.is_error())
        return;
    for (auto const& mapping : mappings.value())
        profile.record_mapping(mapping.base, mapping.end, mapping.offset, mapping.path.view());
}

void Process::note_code_mapping(FlatPtr base, FlatPtr end, u64 offset, StringView path)
{
    if (path.is_empty())
        return;
    if (auto named = String::from_view(path); !named.is_error())
        m_address_space->name_code(base, named.release_value());
    if (auto profile = this->profile())
        profile->record_mapping(base, end, offset, path);
}

void Process::finish_profile(int status)
{
    auto profile = this->profile();
    if (!profile)
        return;
    profile->finish(status);
    stop_profile(*profile);
}

// profile_event(kind, id, name, name_length, size): see Kernel/API/POSIX/profile.h.
ErrorOr<FlatPtr> Process::sys_profile_event(TrapFrame& frame, SyscallArguments const& arguments)
{
    auto const kind = static_cast<u32>(arguments.values[0]);
    u64 const id = arguments.values[1];
    FlatPtr const name = arguments.values[2];
    size_t const name_length = arguments.values[3];
    u64 const size = arguments.values[4];
    auto profile = this->profile();
    if (!profile)
        return Error::from_errno(ENOENT);
    auto& thread = Thread::current();
    switch (kind) {
    case PROFILE_EVENT_KIND_SIGNPOST_EVENT:
    case PROFILE_EVENT_KIND_SIGNPOST_BEGIN:
    case PROFILE_EVENT_KIND_SIGNPOST_END: {
        if (!profile->wants(PROFILE_EVENT_SIGNPOSTS))
            return Error::from_errno(ENOENT);
        char text[longest_signpost_name];
        size_t const length = min(name_length, sizeof(text));
        if (length)
            TRY(copy_from_user(text, name, length));
        // (The kinds are the signposts' own numbers.)
        profile->record_signpost(thread, kind, id, { text, length });
        return 0;
    }
    case PROFILE_EVENT_KIND_ALLOCATION:
        if (!profile->wants(PROFILE_EVENT_ALLOCATIONS))
            return Error::from_errno(ENOENT);
        profile->record_allocation(thread, frame, id, size);
        return 0;
    case PROFILE_EVENT_KIND_FREE:
        if (!profile->wants(PROFILE_EVENT_ALLOCATIONS))
            return Error::from_errno(ENOENT);
        profile->record_free(thread, id);
        return 0;
    default:
        return Error::from_errno(EINVAL);
    }
}

}

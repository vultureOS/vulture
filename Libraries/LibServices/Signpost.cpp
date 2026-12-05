/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/profile.h>
#include <LibSystem/Syscall.h>
#include <os/signpost.h>
#include <string.h>

// <os/signpost.h>: each signpost goes to the kernel, which keeps it if the process's profile wants signposts.

namespace {

os_signpost_id_t s_last_id = OS_SIGNPOST_ID_NULL;

bool is_usable(os_signpost_id_t id)
{
    return id != OS_SIGNPOST_ID_NULL && id != OS_SIGNPOST_ID_INVALID && id != OS_SIGNPOST_ID_EXCLUSIVE;
}

}

os_signpost_id_t os_signpost_id_generate(os_log_t)
{
    for (;;) {
        auto const id = __atomic_add_fetch(&s_last_id, 1, __ATOMIC_RELAXED);
        if (is_usable(id))
            return id;
    }
}

os_signpost_id_t os_signpost_id_make_with_pointer(os_log_t, void const* pointer)
{
    auto const id = static_cast<os_signpost_id_t>(reinterpret_cast<uintptr_t>(pointer));
    return is_usable(id) ? id : OS_SIGNPOST_ID_INVALID;
}

bool os_signpost_enabled(os_log_t)
{
    return true;
}

void vulture_os_signpost_emit(os_log_t, os_signpost_type_t type, os_signpost_id_t id, char const* name)
{
    if (id == OS_SIGNPOST_ID_INVALID || !name)
        return;
    // The kernel's kinds are the signpost types' own numbers.
    static_assert(PROFILE_EVENT_KIND_SIGNPOST_EVENT == OS_SIGNPOST_EVENT && PROFILE_EVENT_KIND_SIGNPOST_BEGIN == OS_SIGNPOST_INTERVAL_BEGIN
        && PROFILE_EVENT_KIND_SIGNPOST_END == OS_SIGNPOST_INTERVAL_END);
    (void)System::syscall(System::Syscall::profile_event, static_cast<unsigned long>(type), id, reinterpret_cast<unsigned long>(name), strlen(name), 0);
}

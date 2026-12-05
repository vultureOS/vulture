/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <os/log.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/cdefs.h>

__BEGIN_DECLS

// Signposts, as on macOS: a moment (an event) or a stretch of time (an interval, begun and ended with the same ID and
// name) that Profiler shows on its timeline. They're recorded only while the process is profiled for them
// (Documentation/Profiling.md); otherwise each is one quick system call that does nothing. The name must be a string
// literal; a message's format and arguments are taken and not yet kept.

typedef uint64_t os_signpost_id_t;
#define OS_SIGNPOST_ID_NULL ((os_signpost_id_t)0)
#define OS_SIGNPOST_ID_INVALID ((os_signpost_id_t)~0ull)
#define OS_SIGNPOST_ID_EXCLUSIVE ((os_signpost_id_t)0xeeeeb0b5b2b2eeeeull)

typedef enum {
    OS_SIGNPOST_EVENT = 0,
    OS_SIGNPOST_INTERVAL_BEGIN = 1,
    OS_SIGNPOST_INTERVAL_END = 2,
} os_signpost_type_t;

// A new ID, different from every other this process has had.
os_signpost_id_t os_signpost_id_generate(os_log_t);
// The same ID each time for the same pointer: for an interval about one object.
os_signpost_id_t os_signpost_id_make_with_pointer(os_log_t, void const*);
bool os_signpost_enabled(os_log_t);
void vulture_os_signpost_emit(os_log_t, os_signpost_type_t, os_signpost_id_t, char const* name);

#define os_signpost_event_emit(log, event_id, name, ...) vulture_os_signpost_emit((log), OS_SIGNPOST_EVENT, (event_id), (name))
#define os_signpost_interval_begin(log, interval_id, name, ...) vulture_os_signpost_emit((log), OS_SIGNPOST_INTERVAL_BEGIN, (interval_id), (name))
#define os_signpost_interval_end(log, interval_id, name, ...) vulture_os_signpost_emit((log), OS_SIGNPOST_INTERVAL_END, (interval_id), (name))

__END_DECLS

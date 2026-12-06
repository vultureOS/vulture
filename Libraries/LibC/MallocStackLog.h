/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <stddef.h>

// With MallocStackLogging, where each block that's out was asked for, in a table `leaks` reads from outside
// (malloc_layout.h). The caller holds malloc's lock.

namespace LibC::MallocStackLog {

// `frame` is the frame record of the function malloc (or calloc, realloc) called to say so: what's above it on the stack
// is malloc and those that called it.
void record(void* block, void* frame);
void forget(void* block);

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/StringView.h>
#include <LibBase/Types.h>

// Each crash, for whoever writes it up: ReportCrash, in each person's session, reads theirs from /dev/crashreports
// as they happen (root reads everyone's). The last few are kept for a reader that's busy. What's in one is
// Documentation's CrashReports.md: lines of "key value", the kernel's names for the addresses, and the registers.
namespace Kernel::CrashReports {

// The most one says.
constexpr size_t largest = 8192;

ErrorOr<void> create_device();
// A crash of a program of `uid`'s.
void add(u32 uid, StringView text);

}

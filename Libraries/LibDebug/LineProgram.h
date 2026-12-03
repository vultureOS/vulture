/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "DebugInfo.h"

namespace Debug {

struct LineSections {
    ReadonlyBytes line;
    ReadonlyBytes str;
    ReadonlyBytes line_str;
};

// Runs a unit's line program (.debug_line, at `offset`) and adds the rows it makes to `rows`, and its files, by full path,
// to `files` (once each). `file_indices` is what the unit's own file numbers are in `files`.
ErrorOr<void> read_line_program(LineSections const&, u64 offset, StringView comp_dir, u8 address_size,
    Vector<DebugInfo::Row>& rows, Vector<String>& files, Vector<u32>& file_indices);

}

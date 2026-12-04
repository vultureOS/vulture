/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/StringView.h>
#include <LibBase/Vector.h>

namespace Core {

// A file, whole: EFBIG if it's larger than `largest`.
[[nodiscard]] ErrorOr<Vector<u8>> read_file(StringView path, size_t largest);

}

/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/String.h>

namespace Core {

// "vultureOS 1.0" and its build, "1A0", as sw_vers says them: what crash reports and `sample` say it ran on.
struct SystemVersion {
    String train;
    String build;
};

ErrorOr<SystemVersion> system_version();

}

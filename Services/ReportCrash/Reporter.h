/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/Optional.h>
#include <LibBase/String.h>
#include <LibDebug/CrashReport.h>

namespace ReportCrash {

struct Written {
    Debug::Crash crash;
    // The .ips file.
    String path;
    // An application's: its bundle and its name, as its menu and Dock show it.
    String bundle_path;
    String application_name;
    String icon;
};

// The next crash the kernel says of, from /dev/crashreports, written up in ~/Library/Logs/DiagnosticReports. Nothing,
// when there wasn't one of this person's to read.
[[nodiscard]] ErrorOr<Optional<Written>> take_one(int crash_reports);

}

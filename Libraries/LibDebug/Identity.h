/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/Optional.h>
#include <LibBase/String.h>
#include <LibBase/StringView.h>
#include <LibDebug/CrashReport.h>

// Who a program is, as a crash report and `sample` say it. (What it runs on: LibCore/SystemVersion.h.)

namespace Debug {

// An application's, from its Info.plist.
struct BundleIdentity {
    // ".../Name.app".
    String bundle_path;
    String identifier;
    // CFBundleShortVersionString and CFBundleVersion; either may be empty.
    String version;
    String build;
};

// The bundle `executable` is the program of (".../Name.app/Contents/MacOS/..."), by its Info.plist; nothing if it
// isn't one's, or the Info.plist can't be read.
[[nodiscard]] Optional<BundleIdentity> bundle_identity(StringView executable, FileReader const&);

}

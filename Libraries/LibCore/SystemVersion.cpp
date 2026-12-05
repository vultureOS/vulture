/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibCore/SystemVersion.h>
#include <errno.h>
#include <sys/utsname.h>

namespace Core {

ErrorOr<SystemVersion> system_version()
{
    utsname system {};
    if (uname(&system) < 0)
        return Error::from_errno(errno);
    StringView const release(system.release);
    SystemVersion version;
    StringBuilder train;
    train.appendff("vultureOS {}", release);
    version.train = TRY(String::from_view(train.view()));
    // A build's name, as sw_vers says it: the version with each dot an A.
    StringBuilder build;
    for (char const c : release)
        build.append(c == '.' ? 'A' : c);
    version.build = TRY(String::from_view(build.view()));
    return version;
}

}

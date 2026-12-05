/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibDebug/Identity.h>
#include <LibJSON/JSON.h>

namespace Debug {

Optional<BundleIdentity> bundle_identity(StringView executable, FileReader const& read_file)
{
    auto const bundle_end = executable.find(".app/Contents/MacOS/"_sv);
    if (!bundle_end.has_value())
        return {};
    BundleIdentity identity;
    identity.bundle_path = MUST(String::from_view(executable.substring_view(0, bundle_end.value() + 4)));
    StringBuilder info_path;
    info_path.appendff("{}/Contents/Info.plist", identity.bundle_path.view());
    auto const bytes = read_file(info_path.view());
    if (!bytes.has_value())
        return {};
    auto const info = JSON::parse(StringView(reinterpret_cast<char const*>(bytes->data()), bytes->size()));
    if (info.is_error() || !info.value().is_object())
        return {};
    auto const& object = info.value();
    identity.identifier = MUST(String::from_view(object.get_string("CFBundleIdentifier"_sv).value_or(StringView {})));
    identity.version = MUST(String::from_view(object.get_string("CFBundleShortVersionString"_sv).value_or(StringView {})));
    identity.build = MUST(String::from_view(object.get_string("CFBundleVersion"_sv).value_or(StringView {})));
    return identity;
}

}

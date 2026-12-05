/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/Function.h>
#include <LibBase/HashMap.h>
#include <LibBase/Optional.h>
#include <LibBase/OwnPtr.h>
#include <LibBase/String.h>
#include <LibBase/StringView.h>
#include <LibBase/Vector.h>
#include <LibDebug/CrashReport.h>

// A profile, as /dev/profile says it (Kernel/API/POSIX/profile.h): read from its records, and its addresses named. What
// `sample` and Profiler show (Documentation/Profiling.md).

namespace Debug {

struct ProfileSample {
    u32 thread { 0 };
    u64 time { 0 };
    bool running { false };
    // The innermost first.
    Vector<u64> frames;
};

struct ProfileSignpost {
    u32 thread { 0 };
    u64 time { 0 };
    u32 kind { 0 }; // PROFILE_SIGNPOST_*.
    u64 id { 0 };
    String name;
};

struct ProfileAllocation {
    u32 thread { 0 };
    u64 time { 0 };
    u64 address { 0 };
    u64 size { 0 };
    // When it was freed, if it was.
    Optional<u64> freed;
    Vector<u64> frames;
};

struct ProfileThread {
    u32 id { 0 };
    String name;
};

// Code, from a file: the program and its dynamic linker by how far they were moved, a library by where its file is.
struct ProfileImage {
    String path;
    // The program's and the linker's: an address less this is the file's.
    Optional<u64> bias;
    // A library's: [start, end) is its file from `offset` on.
    u64 start { 0 };
    u64 end { 0 };
    u64 offset { 0 };
};

struct Profile {
    i32 pid { 0 };
    i32 parent { 0 };
    String path;
    u64 first_time { 0 };
    u64 last_time { 0 };
    Optional<int> exit_status;
    u64 lost { 0 };
    Vector<ProfileThread> threads;
    Vector<ProfileSample> samples;
    Vector<ProfileSignpost> signposts;
    Vector<ProfileAllocation> allocations;
    Vector<ProfileImage> images;

    [[nodiscard]] StringView thread_name(u32 id) const;
    // The program's name: the last part of its path.
    [[nodiscard]] StringView name() const;
};

// Reads records as they come, a read's worth at a time: none is ever cut in two.
class ProfileReader {
public:
    ErrorOr<void> add(ReadonlyBytes records);
    [[nodiscard]] Profile& profile() { return m_profile; }
    [[nodiscard]] bool has_ended() const { return m_profile.exit_status.has_value(); }

private:
    ErrorOr<void> add_record(u16 type, u32 thread, u64 time, ReadonlyBytes record);

    Profile m_profile;
};

// An address, named: its function, how far into it, its image, and its file and line if the image's DWARF says.
struct ProfileSymbol {
    String function;
    u64 offset { 0 };
    String image;
    String image_path;
    String file;
    u32 line { 0 };
    // Where the image is, in the process: for Binary Images.
    u64 image_start { 0 };
    u64 image_end { 0 };
};

class ProfileSymbolizer {
public:
    ProfileSymbolizer(Profile const&, FileReader);
    ~ProfileSymbolizer();

    // A return address is looked up a byte before, as it's the call that's wanted.
    ProfileSymbol const& symbolize(u64 address, bool is_return_address);

    // Each image, where it is in the process, in the order the profile told of them.
    struct ImageRange {
        u64 start { 0 };
        u64 end { 0 };
        StringView name;
        StringView path;
    };
    [[nodiscard]] Vector<ImageRange> image_ranges() const;

private:
    struct LoadedImage;

    LoadedImage* image_for(u64 address, u64& address_in_file);

    FileReader m_read_file;
    Vector<OwnPtr<LoadedImage>> m_images;
    // By address, and whether it's a return address.
    HashMap<u64, OwnPtr<ProfileSymbol>> m_cache;
};

}

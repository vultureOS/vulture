/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/profile.h>
#include <LibDebug/DebugInfo.h>
#include <LibDebug/Profile.h>
#include <LibELF/Demangle.h>
#include <LibELF/Image.h>

namespace Debug {

namespace {

constexpr size_t header_size = sizeof(vulture_profile_record);

StringView last_component(StringView path)
{
    auto const slash = path.find_last('/');
    return slash.has_value() ? path.substring_view(slash.value() + 1) : path;
}

template<typename T>
ErrorOr<T> fixed_part(ReadonlyBytes record)
{
    if (record.size() < sizeof(T))
        return Error::from_string_literal("a profile's record is too short");
    T value;
    __builtin_memcpy(&value, record.data(), sizeof(T));
    return value;
}

// What follows a record's fixed part: a string of `length` with its terminating zero.
ErrorOr<String> text_after(ReadonlyBytes record, size_t fixed, u32 length)
{
    if (length == 0 || fixed + length > record.size())
        return Error::from_string_literal("a profile's record says more than it has");
    return String::from_view({ reinterpret_cast<char const*>(record.data() + fixed), length - 1 });
}

ErrorOr<Vector<u64>> frames_after(ReadonlyBytes record, size_t fixed, u32 depth)
{
    if (fixed + static_cast<size_t>(depth) * sizeof(u64) > record.size())
        return Error::from_string_literal("a profile's record says more than it has");
    Vector<u64> frames;
    TRY(frames.try_resize(depth));
    __builtin_memcpy(frames.data(), record.data() + fixed, depth * sizeof(u64));
    return frames;
}

}

StringView Profile::thread_name(u32 id) const
{
    for (auto const& thread : threads) {
        if (thread.id == id)
            return thread.name.view();
    }
    return {};
}

StringView Profile::name() const
{
    return last_component(path.view());
}

ErrorOr<void> ProfileReader::add(ReadonlyBytes records)
{
    size_t at = 0;
    while (at + header_size <= records.size()) {
        vulture_profile_record header;
        __builtin_memcpy(&header, records.data() + at, header_size);
        if (header.size < header_size || at + header.size > records.size())
            return Error::from_string_literal("a profile's record is cut short");
        TRY(add_record(header.type, header.thread, header.time, records.slice(at, header.size)));
        at += header.size;
    }
    if (at != records.size())
        return Error::from_string_literal("a profile's record is cut short");
    return {};
}

ErrorOr<void> ProfileReader::add_record(u16 type, u32 thread, u64 time, ReadonlyBytes record)
{
    auto& profile = m_profile;
    if (profile.first_time == 0)
        profile.first_time = time;
    profile.last_time = time;
    switch (type) {
    case PROFILE_RECORD_SAMPLE: {
        auto const fixed = TRY(fixed_part<vulture_profile_sample>(record));
        ProfileSample sample { thread, time, (fixed.flags & PROFILE_SAMPLE_RUNNING) != 0, TRY(frames_after(record, sizeof(fixed), fixed.depth)) };
        return profile.samples.try_append(move(sample));
    }
    case PROFILE_RECORD_IMAGE: {
        auto const fixed = TRY(fixed_part<vulture_profile_image>(record));
        ProfileImage image;
        image.path = TRY(text_after(record, sizeof(fixed), fixed.path_length));
        image.bias = fixed.bias;
        return profile.images.try_append(move(image));
    }
    case PROFILE_RECORD_MAPPING: {
        auto const fixed = TRY(fixed_part<vulture_profile_mapping>(record));
        ProfileImage image;
        image.path = TRY(text_after(record, sizeof(fixed), fixed.path_length));
        image.start = fixed.start;
        image.end = fixed.end;
        image.offset = fixed.offset;
        return profile.images.try_append(move(image));
    }
    case PROFILE_RECORD_SIGNPOST: {
        auto const fixed = TRY(fixed_part<vulture_profile_signpost>(record));
        ProfileSignpost signpost { thread, time, fixed.kind, fixed.id, TRY(text_after(record, sizeof(fixed), fixed.name_length)) };
        return profile.signposts.try_append(move(signpost));
    }
    case PROFILE_RECORD_ALLOCATION: {
        auto const fixed = TRY(fixed_part<vulture_profile_allocation>(record));
        ProfileAllocation allocation { thread, time, fixed.address, fixed.size, {}, TRY(frames_after(record, sizeof(fixed), fixed.depth)) };
        return profile.allocations.try_append(move(allocation));
    }
    case PROFILE_RECORD_FREE: {
        auto const fixed = TRY(fixed_part<vulture_profile_free>(record));
        // The newest block at that address that's still there.
        for (size_t i = profile.allocations.size(); i > 0; --i) {
            auto& allocation = profile.allocations[i - 1];
            if (allocation.address == fixed.address && !allocation.freed.has_value()) {
                allocation.freed = time;
                break;
            }
        }
        return {};
    }
    case PROFILE_RECORD_THREAD: {
        auto const fixed = TRY(fixed_part<vulture_profile_thread>(record));
        auto name = TRY(text_after(record, sizeof(fixed), fixed.name_length));
        for (auto& known : profile.threads) {
            if (known.id == thread) {
                known.name = move(name);
                return {};
            }
        }
        return profile.threads.try_append({ thread, move(name) });
    }
    case PROFILE_RECORD_EXIT:
        profile.exit_status = TRY(fixed_part<vulture_profile_exit>(record)).status;
        return {};
    case PROFILE_RECORD_LOST:
        profile.lost += TRY(fixed_part<vulture_profile_lost>(record)).count;
        return {};
    case PROFILE_RECORD_PROCESS: {
        auto const fixed = TRY(fixed_part<vulture_profile_process>(record));
        profile.pid = fixed.pid;
        profile.parent = fixed.parent;
        profile.path = TRY(text_after(record, sizeof(fixed), fixed.path_length));
        // A new program: what was mapped is gone.
        profile.images.clear();
        return {};
    }
    default:
        // Something newer than this: passed over.
        return {};
    }
}

struct ProfileSymbolizer::LoadedImage {
    ProfileImage const* image { nullptr };
    Vector<u8> bytes;
    Optional<ELF::Image> elf;
    Vector<u8> debug_bytes;
    OwnPtr<DebugInfo> debug;
    String name;
    u64 lowest { 0 };
    u64 highest { 0 };
};

ProfileSymbolizer::ProfileSymbolizer(Profile const& profile, FileReader read_file)
    : m_read_file(move(read_file))
{
    for (auto const& image : profile.images) {
        auto loaded = MUST(try_make<LoadedImage>());
        loaded->image = &image;
        loaded->name = MUST(String::from_view(last_component(image.path.view())));
        if (auto bytes = m_read_file(image.path.view()); bytes.has_value()) {
            loaded->bytes = move(bytes.value());
            if (auto parsed = ELF::Image::parse(loaded->bytes.span()); !parsed.is_error()) {
                loaded->elf = parsed.release_value();
                if (auto soname = loaded->elf->soname(); soname.has_value())
                    loaded->name = MUST(String::from_view(soname.value()));
            }
        }
        StringBuilder symbols;
        symbols.appendff("{}.dSYM/Contents/Resources/DWARF/{}", image.path.view(), last_component(image.path.view()));
        if (auto bytes = m_read_file(symbols.view()); bytes.has_value()) {
            loaded->debug_bytes = move(bytes.value());
            if (auto info = DebugInfo::load(loaded->debug_bytes.span()); !info.is_error())
                loaded->debug = info.release_value();
        }
        // Where it is in the process: a library's mapping, or the program's segments, moved.
        if (image.bias.has_value() && loaded->elf.has_value()) {
            for (auto const& segment : loaded->elf->program_headers()) {
                if (segment.p_type != 1 /* PT_LOAD */)
                    continue;
                u64 const start = segment.p_vaddr + image.bias.value();
                if (loaded->lowest == 0 || start < loaded->lowest)
                    loaded->lowest = start;
                loaded->highest = max(loaded->highest, start + segment.p_memsz);
            }
        } else if (!image.bias.has_value()) {
            loaded->lowest = image.start;
            loaded->highest = image.end;
        }
        m_images.append(move(loaded));
    }
}

ProfileSymbolizer::~ProfileSymbolizer() = default;

Vector<ProfileSymbolizer::ImageRange> ProfileSymbolizer::image_ranges() const
{
    Vector<ImageRange> ranges;
    for (auto const& loaded : m_images) {
        if (loaded->highest > loaded->lowest)
            ranges.append({ loaded->lowest, loaded->highest, loaded->name.view(), loaded->image->path.view() });
    }
    return ranges;
}

ProfileSymbolizer::LoadedImage* ProfileSymbolizer::image_for(u64 address, u64& address_in_file)
{
    // A library's code is exactly where its mapping says; the newest mapping there, if something else was there before.
    for (size_t i = m_images.size(); i > 0; --i) {
        auto& loaded = m_images[i - 1];
        auto const& image = *loaded->image;
        if (image.bias.has_value() || address < image.start || address >= image.end || !loaded->elf.has_value())
            continue;
        auto const in_file = loaded->elf->address_of_offset(image.offset + (address - image.start));
        if (!in_file.has_value())
            continue;
        address_in_file = in_file.value();
        return loaded.ptr();
    }
    for (auto& loaded : m_images) {
        auto const& image = *loaded->image;
        if (!image.bias.has_value() || !loaded->elf.has_value() || !loaded->elf->contains_address(address - image.bias.value()))
            continue;
        address_in_file = address - image.bias.value();
        return loaded.ptr();
    }
    return nullptr;
}

ProfileSymbol const& ProfileSymbolizer::symbolize(u64 address, bool is_return_address)
{
    u64 const key = (address << 1) | (is_return_address ? 1 : 0);
    if (auto* cached = m_cache.get(key))
        return **cached;
    auto symbol = MUST(try_make<ProfileSymbol>());
    u64 in_file = 0;
    if (auto* loaded = image_for(address, in_file)) {
        symbol->image = MUST(String::from_view(loaded->name.view()));
        symbol->image_path = MUST(String::from_view(loaded->image->path.view()));
        symbol->image_start = loaded->lowest;
        symbol->image_end = loaded->highest;
        // A return address is after the call: the call's the one that's wanted.
        u64 const looked_up = in_file - (is_return_address ? 1 : 0);
        if (auto found = loaded->elf->find_symbol(looked_up); found.has_value()) {
            StringBuilder name;
            if (!ELF::demangle(found->name, name))
                name.append(found->name);
            symbol->function = MUST(String::from_view(name.view()));
            symbol->offset = in_file - found->address;
        } else if (auto const* function = loaded->debug ? loaded->debug->function_at(looked_up) : nullptr; function) {
            symbol->function = MUST(String::from_view(function->name.view()));
            symbol->offset = in_file - function->low_pc;
        }
        if (loaded->debug) {
            if (auto location = loaded->debug->location_of(looked_up); location.has_value() && location->line) {
                symbol->file = MUST(String::from_view(last_component(location->file.view())));
                symbol->line = location->line;
            }
        }
    }
    auto& stored = *symbol;
    m_cache.set(key, move(symbol));
    return stored;
}

}

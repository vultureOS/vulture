/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "LineProgram.h"
#include "Reader.h"
#include <LibBase/String.h>

namespace Debug {

namespace {

// DW_LNCT_* and the forms a line table's entries are written in (DWARF 5, 6.2.4.1).
constexpr u64 content_path = 1, content_directory_index = 2;
constexpr u64 form_block = 0x09, form_block1 = 0x0a, form_data1 = 0x0b, form_data2 = 0x05, form_data4 = 0x06, form_data8 = 0x07,
              form_data16 = 0x1e, form_string = 0x08, form_strp = 0x0e, form_line_strp = 0x1f, form_udata = 0x0f;

struct EntryFormat {
    u64 content { 0 };
    u64 form { 0 };
};

struct Field {
    StringView string;
    u64 number { 0 };
};

ErrorOr<Field> read_field(Reader& reader, u64 form, LineSections const& sections)
{
    Field field;
    switch (form) {
    case form_string:
        field.string = reader.read_cstring();
        break;
    case form_line_strp:
        field.string = Reader::string_at(sections.line_str, reader.read_u32());
        break;
    case form_strp:
        field.string = Reader::string_at(sections.str, reader.read_u32());
        break;
    case form_udata:
        field.number = reader.read_uleb();
        break;
    case form_data1:
        field.number = reader.read_u8();
        break;
    case form_data2:
        field.number = reader.read_u16();
        break;
    case form_data4:
        field.number = reader.read_u32();
        break;
    case form_data8:
        field.number = reader.read_u64();
        break;
    case form_data16:
        reader.skip(16);
        break;
    case form_block:
        reader.skip(reader.read_uleb());
        break;
    case form_block1:
        reader.skip(reader.read_u8());
        break;
    default:
        return Error::from_string_literal("DWARF: a line table's entry is in a form that isn't read");
    }
    return field;
}

ErrorOr<Vector<EntryFormat>> read_formats(Reader& reader)
{
    Vector<EntryFormat> formats;
    u8 const count = reader.read_u8();
    for (u8 i = 0; i < count; ++i)
        TRY(formats.try_append(EntryFormat { reader.read_uleb(), reader.read_uleb() }));
    return formats;
}

String joined(StringView directory, StringView name)
{
    if (name.starts_with('/') || directory.is_empty())
        return MUST(String::from_view(name));
    StringBuilder path;
    path.append(directory);
    if (!directory.ends_with('/'))
        path.append('/');
    path.append(name);
    return MUST(path.to_string());
}

u32 file_index(Vector<String>& files, String path)
{
    for (u32 i = 0; i < files.size(); ++i) {
        if (files[i].view() == path.view())
            return i;
    }
    files.append(move(path));
    return static_cast<u32>(files.size() - 1);
}

}

ErrorOr<void> read_line_program(LineSections const& sections, u64 offset, StringView comp_dir, u8 address_size,
    Vector<DebugInfo::Row>& rows, Vector<String>& files, Vector<u32>& file_indices)
{
    if (offset >= sections.line.size())
        return Error::from_string_literal("DWARF: a unit's line table is past the end");
    Reader reader(sections.line, static_cast<size_t>(offset));
    u64 const length = reader.read_u32();
    if (length >= 0xfffffff0)
        return Error::from_string_literal("DWARF: 64-bit DWARF isn't read");
    u64 const end = reader.offset() + length;
    if (end > sections.line.size())
        return Error::from_string_literal("DWARF: a line table runs off the end");
    u16 const version = reader.read_u16();
    if (version < 2 || version > 5)
        return Error::from_string_literal("DWARF: a line table of a version that isn't read");
    if (version >= 5) {
        address_size = reader.read_u8();
        (void)reader.read_u8(); // The segment selector's size.
    }
    u64 const header_length = reader.read_u32();
    u64 const program_start = reader.offset() + header_length;
    u8 const minimum_instruction_length = reader.read_u8();
    if (version >= 4)
        (void)reader.read_u8(); // Operations per instruction: one, on everything this reads.
    bool const default_is_statement = reader.read_u8() != 0;
    i8 const line_base = static_cast<i8>(reader.read_u8());
    u8 const line_range = reader.read_u8();
    u8 const opcode_base = reader.read_u8();
    if (line_range == 0 || opcode_base == 0)
        return Error::from_string_literal("DWARF: a line table's header makes no sense");
    Vector<u8> argument_counts;
    for (u8 i = 1; i < opcode_base; ++i)
        TRY(argument_counts.try_append(reader.read_u8()));

    // Its directories and files.
    Vector<String> directories;
    file_indices.clear();
    if (version >= 5) {
        auto const directory_formats = TRY(read_formats(reader));
        u64 const directory_count = reader.read_uleb();
        for (u64 i = 0; i < directory_count && !reader.failed(); ++i) {
            StringView path;
            for (auto const& format : directory_formats) {
                auto const field = TRY(read_field(reader, format.form, sections));
                if (format.content == content_path)
                    path = field.string;
            }
            TRY(directories.try_append(i == 0 || path.starts_with('/') ? joined({}, path) : joined(comp_dir, path)));
        }
        auto const file_formats = TRY(read_formats(reader));
        u64 const file_count = reader.read_uleb();
        for (u64 i = 0; i < file_count && !reader.failed(); ++i) {
            StringView name;
            u64 directory = 0;
            for (auto const& format : file_formats) {
                auto const field = TRY(read_field(reader, format.form, sections));
                if (format.content == content_path)
                    name = field.string;
                else if (format.content == content_directory_index)
                    directory = field.number;
            }
            auto const in = directory < directories.size() ? directories[directory].view() : comp_dir;
            TRY(file_indices.try_append(file_index(files, joined(in, name))));
        }
    } else {
        TRY(directories.try_append(MUST(String::from_view(comp_dir))));
        for (;;) {
            auto const path = reader.read_cstring();
            if (path.is_empty() || reader.failed())
                break;
            TRY(directories.try_append(path.starts_with('/') ? joined({}, path) : joined(comp_dir, path)));
        }
        // Numbered from one: what's at zero is never used.
        TRY(file_indices.try_append(0));
        for (;;) {
            auto const name = reader.read_cstring();
            if (name.is_empty() || reader.failed())
                break;
            u64 const directory = reader.read_uleb();
            (void)reader.read_uleb();
            (void)reader.read_uleb();
            auto const in = directory < directories.size() ? directories[directory].view() : comp_dir;
            TRY(file_indices.try_append(file_index(files, joined(in, name))));
        }
        if (file_indices.size() > 1)
            file_indices[0] = file_indices[1];
    }
    if (reader.failed())
        return Error::from_string_literal("DWARF: a line table's header runs off the end");

    // The program.
    reader.seek(static_cast<size_t>(program_start));
    u64 address = 0;
    u64 file = 1;
    u32 line = 1;
    u32 column = 0;
    bool is_statement = default_is_statement;
    auto emit = [&](bool end_of_sequence) {
        DebugInfo::Row row;
        row.address = address;
        row.file = file < file_indices.size() ? file_indices[file] : 0;
        row.line = line;
        row.column = column;
        row.is_statement = is_statement;
        row.end_of_sequence = end_of_sequence;
        rows.append(row);
    };
    auto reset = [&] {
        address = 0;
        file = 1;
        line = 1;
        column = 0;
        is_statement = default_is_statement;
    };
    while (reader.offset() < end && !reader.failed()) {
        u8 const opcode = reader.read_u8();
        if (opcode >= opcode_base) {
            u8 const adjusted = static_cast<u8>(opcode - opcode_base);
            address += (adjusted / line_range) * minimum_instruction_length;
            line = static_cast<u32>(static_cast<i64>(line) + line_base + adjusted % line_range);
            emit(false);
            continue;
        }
        switch (opcode) {
        case 0: {
            u64 const extended_length = reader.read_uleb();
            if (extended_length == 0)
                break;
            size_t const extended_end = reader.offset() + static_cast<size_t>(extended_length);
            u8 const extended = reader.read_u8();
            if (extended == 1) {
                emit(true);
                reset();
            } else if (extended == 2) {
                address = reader.read_sized(address_size);
            }
            reader.seek(extended_end);
            break;
        }
        case 1:
            emit(false);
            break;
        case 2:
            address += reader.read_uleb() * minimum_instruction_length;
            break;
        case 3:
            line = static_cast<u32>(static_cast<i64>(line) + reader.read_sleb());
            break;
        case 4:
            file = reader.read_uleb();
            break;
        case 5:
            column = static_cast<u32>(reader.read_uleb());
            break;
        case 6:
            is_statement = !is_statement;
            break;
        case 8:
            address += ((255 - opcode_base) / line_range) * minimum_instruction_length;
            break;
        case 9:
            address += reader.read_u16();
            break;
        default:
            // Ones with nothing to do here (set_basic_block, prologue_end, epilogue_begin, set_isa) and any not known:
            // their arguments are numbers, as many as the header says.
            for (u8 i = 0; i < argument_counts[opcode - 1]; ++i)
                (void)reader.read_uleb();
            break;
        }
    }
    if (reader.failed())
        return Error::from_string_literal("DWARF: a line program runs off the end");
    return {};
}

}

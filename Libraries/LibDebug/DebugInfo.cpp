/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "DebugInfo.h"
#include "LineProgram.h"
#include "Reader.h"
#include <LibBase/QuickSort.h>
#include <LibBase/String.h>
#include <LibELF/Image.h>

namespace Debug {

namespace {

// The numbers DWARF gives things (DWARF 5, section 7), as many of them as are needed here.
namespace Tag {
constexpr u64 array_type = 0x01, class_type = 0x02, enumeration_type = 0x04, formal_parameter = 0x05,
              member = 0x0d, pointer_type = 0x0f, reference_type = 0x10, compile_unit = 0x11, structure_type = 0x13,
              typedef_ = 0x16, union_type = 0x17, inlined_subroutine = 0x1d, subrange_type = 0x21, base_type = 0x24,
              const_type = 0x26, subprogram = 0x2e, variable = 0x34, volatile_type = 0x35, rvalue_reference_type = 0x42;
}
namespace Attribute {
constexpr u64 location = 0x02, name = 0x03, byte_size = 0x0b, stmt_list = 0x10, low_pc = 0x11, high_pc = 0x12,
              comp_dir = 0x1b, upper_bound = 0x2f, count = 0x37, data_member_location = 0x38, decl_file = 0x3a,
              decl_line = 0x3b, encoding = 0x3e, frame_base = 0x40, specification = 0x47, type = 0x49,
              str_offsets_base = 0x72, addr_base = 0x73;
}
namespace Form {
constexpr u64 addr = 0x01, block2 = 0x03, block4 = 0x04, data2 = 0x05, data4 = 0x06, data8 = 0x07, string = 0x08,
              block = 0x09, block1 = 0x0a, data1 = 0x0b, flag = 0x0c, sdata = 0x0d, strp = 0x0e, udata = 0x0f,
              ref_addr = 0x10, ref1 = 0x11, ref2 = 0x12, ref4 = 0x13, ref8 = 0x14, ref_udata = 0x15, indirect = 0x16,
              sec_offset = 0x17, exprloc = 0x18, flag_present = 0x19, strx = 0x1a, addrx = 0x1b, ref_sup4 = 0x1c,
              strp_sup = 0x1d, data16 = 0x1e, line_strp = 0x1f, ref_sig8 = 0x20, implicit_const = 0x21,
              loclistx = 0x22, rnglistx = 0x23, ref_sup8 = 0x24, strx1 = 0x25, strx2 = 0x26, strx3 = 0x27, strx4 = 0x28,
              addrx1 = 0x29, addrx2 = 0x2a, addrx3 = 0x2b, addrx4 = 0x2c;
}

struct Sections {
    ReadonlyBytes info, abbrev, str, line, line_str, str_offsets, addr;
};

struct AttributeSpec {
    u64 name { 0 };
    u64 form { 0 };
    i64 implicit_const { 0 };
};

struct Abbreviation {
    u64 tag { 0 };
    bool has_children { false };
    Vector<AttributeSpec> attributes;
};

// An attribute's value as it was written: what it means can depend on the unit's bases, read later.
struct Value {
    u64 form { 0 };
    u64 number { 0 };
    i64 signed_number { 0 };
    ReadonlyBytes block;
    StringView string;
};

struct Entry {
    u64 offset { 0 };
    u64 tag { 0 };
    u32 depth { 0 };
    Vector<AttributeSpec> specs;
    Vector<Value> values;

    Value const* get(u64 name) const
    {
        for (size_t i = 0; i < specs.size(); ++i) {
            if (specs[i].name == name)
                return &values[i];
        }
        return nullptr;
    }
};

struct Unit {
    u16 version { 0 };
    u8 address_size { 8 };
    u64 str_offsets_base { 8 };
    u64 addr_base { 8 };
    Vector<Entry> entries;
};

ErrorOr<HashMap<u64, Abbreviation>> read_abbreviations(ReadonlyBytes section, u64 offset)
{
    HashMap<u64, Abbreviation> table;
    Reader reader(section, offset < section.size() ? static_cast<size_t>(offset) : section.size());
    for (;;) {
        u64 const code = reader.read_uleb();
        if (reader.failed())
            return Error::from_string_literal("DWARF: abbreviations run off the end");
        if (code == 0)
            break;
        Abbreviation abbreviation;
        abbreviation.tag = reader.read_uleb();
        abbreviation.has_children = reader.read_u8() != 0;
        for (;;) {
            AttributeSpec spec;
            spec.name = reader.read_uleb();
            spec.form = reader.read_uleb();
            if (spec.form == Form::implicit_const)
                spec.implicit_const = reader.read_sleb();
            if (reader.failed())
                return Error::from_string_literal("DWARF: abbreviations run off the end");
            if (spec.name == 0 && spec.form == 0)
                break;
            TRY(abbreviation.attributes.try_append(spec));
        }
        TRY(table.try_set(code, move(abbreviation)));
    }
    return table;
}

ErrorOr<Value> read_value(Reader& reader, u64 form, i64 implicit_const, Unit const& unit, u64 unit_offset)
{
    Value value;
    value.form = form;
    switch (form) {
    case Form::addr:
        value.number = reader.read_sized(unit.address_size);
        break;
    case Form::data1:
    case Form::ref1:
    case Form::flag:
    case Form::strx1:
    case Form::addrx1:
        value.number = reader.read_u8();
        break;
    case Form::data2:
    case Form::ref2:
    case Form::strx2:
    case Form::addrx2:
        value.number = reader.read_u16();
        break;
    case Form::strx3:
    case Form::addrx3:
        value.number = reader.read_u24();
        break;
    case Form::data4:
    case Form::ref4:
    case Form::strp:
    case Form::line_strp:
    case Form::sec_offset:
    case Form::ref_addr:
    case Form::strx4:
    case Form::addrx4:
    case Form::ref_sup4:
    case Form::strp_sup:
        value.number = reader.read_u32();
        break;
    case Form::data8:
    case Form::ref8:
    case Form::ref_sig8:
    case Form::ref_sup8:
        value.number = reader.read_u64();
        break;
    case Form::data16:
        value.block = reader.read_bytes(16);
        break;
    case Form::sdata:
        value.signed_number = reader.read_sleb();
        value.number = static_cast<u64>(value.signed_number);
        break;
    case Form::udata:
    case Form::ref_udata:
    case Form::strx:
    case Form::addrx:
    case Form::loclistx:
    case Form::rnglistx:
        value.number = reader.read_uleb();
        break;
    case Form::string:
        value.string = reader.read_cstring();
        break;
    case Form::block1:
        value.block = reader.read_bytes(reader.read_u8());
        break;
    case Form::block2:
        value.block = reader.read_bytes(reader.read_u16());
        break;
    case Form::block4:
        value.block = reader.read_bytes(reader.read_u32());
        break;
    case Form::block:
    case Form::exprloc:
        value.block = reader.read_bytes(reader.read_uleb());
        break;
    case Form::flag_present:
        value.number = 1;
        break;
    case Form::implicit_const:
        value.signed_number = implicit_const;
        value.number = static_cast<u64>(implicit_const);
        break;
    case Form::indirect:
        return read_value(reader, reader.read_uleb(), implicit_const, unit, unit_offset);
    default:
        return Error::from_string_literal("DWARF: an attribute's form isn't one that's known");
    }
    // References within the unit are from its start: made absolute, they're the same as a DIE's offset.
    if (form == Form::ref1 || form == Form::ref2 || form == Form::ref4 || form == Form::ref8 || form == Form::ref_udata)
        value.number += unit_offset;
    if (reader.failed())
        return Error::from_string_literal("DWARF: an attribute runs off the end");
    return value;
}

bool is_string_form(u64 form)
{
    return form == Form::string || form == Form::strp || form == Form::line_strp || form == Form::strx || form == Form::strx1
        || form == Form::strx2 || form == Form::strx3 || form == Form::strx4;
}

StringView string_of(Value const& value, Unit const& unit, Sections const& sections)
{
    switch (value.form) {
    case Form::string:
        return value.string;
    case Form::strp:
        return Reader::string_at(sections.str, value.number);
    case Form::line_strp:
        return Reader::string_at(sections.line_str, value.number);
    case Form::strx:
    case Form::strx1:
    case Form::strx2:
    case Form::strx3:
    case Form::strx4: {
        Reader offsets(sections.str_offsets);
        offsets.seek(static_cast<size_t>(unit.str_offsets_base + value.number * 4));
        u32 const offset = offsets.read_u32();
        if (offsets.failed())
            return {};
        return Reader::string_at(sections.str, offset);
    }
    default:
        return {};
    }
}

u64 address_of(Value const& value, Unit const& unit, Sections const& sections)
{
    switch (value.form) {
    case Form::addrx:
    case Form::addrx1:
    case Form::addrx2:
    case Form::addrx3:
    case Form::addrx4: {
        Reader addresses(sections.addr);
        addresses.seek(static_cast<size_t>(unit.addr_base + value.number * unit.address_size));
        return addresses.read_sized(unit.address_size);
    }
    default:
        return value.number;
    }
}

bool is_address_form(u64 form)
{
    return form == Form::addr || form == Form::addrx || form == Form::addrx1 || form == Form::addrx2 || form == Form::addrx3
        || form == Form::addrx4;
}

String copy(StringView text)
{
    return MUST(String::from_view(text));
}

ErrorOr<void> append_bytes(Vector<u8>& to, ReadonlyBytes bytes)
{
    TRY(to.try_ensure_capacity(to.size() + bytes.size()));
    for (auto byte : bytes)
        to.append(byte);
    return {};
}

}

class Loader {
public:
    Loader(DebugInfo& info, Sections const& sections)
        : m_info(info)
        , m_sections(sections)
    {
    }

    ErrorOr<void> load()
    {
        Reader units(m_sections.info);
        while (!units.at_end()) {
            u64 const unit_offset = units.offset();
            u64 const length = units.read_u32();
            if (length >= 0xfffffff0)
                return Error::from_string_literal("DWARF: 64-bit DWARF isn't read");
            u64 const end = units.offset() + length;
            if (units.failed() || end > m_sections.info.size())
                return Error::from_string_literal("DWARF: a unit runs off the end");
            Unit unit;
            unit.version = units.read_u16();
            u64 abbreviations_offset = 0;
            if (unit.version >= 5) {
                u8 const unit_type = units.read_u8();
                unit.address_size = units.read_u8();
                abbreviations_offset = units.read_u32();
                // Only full units (DW_UT_compile, DW_UT_partial): others are skipped.
                if (unit_type != 0x01 && unit_type != 0x03) {
                    units.seek(static_cast<size_t>(end));
                    continue;
                }
            } else if (unit.version >= 2) {
                abbreviations_offset = units.read_u32();
                unit.address_size = units.read_u8();
            } else {
                return Error::from_string_literal("DWARF: a unit of a version that isn't read");
            }
            auto abbreviations = TRY(read_abbreviations(m_sections.abbrev, abbreviations_offset));
            TRY(read_entries(units, end, unit_offset, unit, abbreviations));
            TRY(take_unit(unit));
            units.seek(static_cast<size_t>(end));
        }
        TRY(resolve_types());
        sort_rows();
        return {};
    }

private:
    ErrorOr<void> read_entries(Reader& reader, u64 end, u64 unit_offset, Unit& unit, HashMap<u64, Abbreviation> const& abbreviations)
    {
        u32 depth = 0;
        while (reader.offset() < end) {
            u64 const offset = reader.offset();
            u64 const code = reader.read_uleb();
            if (reader.failed())
                return Error::from_string_literal("DWARF: an entry runs off the end");
            if (code == 0) {
                if (depth > 0)
                    --depth;
                continue;
            }
            auto const* abbreviation = abbreviations.get(code);
            if (!abbreviation)
                return Error::from_string_literal("DWARF: an entry's abbreviation isn't in its table");
            Entry entry;
            entry.offset = offset;
            entry.tag = abbreviation->tag;
            entry.depth = depth;
            for (auto const& spec : abbreviation->attributes) {
                TRY(entry.specs.try_append(spec));
                TRY(entry.values.try_append(TRY(read_value(reader, spec.form, spec.implicit_const, unit, unit_offset))));
            }
            // The bases a unit's strings and addresses are found from are its own attributes.
            if (entry.tag == Tag::compile_unit) {
                if (auto const* base = entry.get(Attribute::str_offsets_base))
                    unit.str_offsets_base = base->number;
                if (auto const* base = entry.get(Attribute::addr_base))
                    unit.addr_base = base->number;
            }
            if (abbreviation->has_children)
                ++depth;
            TRY(unit.entries.try_append(move(entry)));
        }
        return {};
    }

    StringView string(Entry const& entry, u64 attribute, Unit const& unit) const
    {
        auto const* value = entry.get(attribute);
        if (!value || !is_string_form(value->form))
            return {};
        return string_of(*value, unit, m_sections);
    }

    Optional<u64> number(Entry const& entry, u64 attribute) const
    {
        auto const* value = entry.get(attribute);
        if (!value || !value->block.is_empty())
            return {};
        return value->number;
    }

    ErrorOr<void> take_unit(Unit const& unit)
    {
        if (unit.entries.is_empty())
            return {};
        auto const& top = unit.entries[0];
        auto const comp_dir = string(top, Attribute::comp_dir, unit);
        Vector<u32> file_indices;
        if (auto const lines = number(top, Attribute::stmt_list); lines.has_value())
            TRY(read_line_program(lines.value(), comp_dir, unit, file_indices));

        HashMap<u64, StringView> declared_names;
        for (auto const& entry : unit.entries) {
            if (entry.tag == Tag::subprogram)
                (void)declared_names.try_set(entry.offset, string(entry, Attribute::name, unit));
        }

        for (size_t i = 0; i < unit.entries.size(); ++i) {
            auto const& entry = unit.entries[i];
            switch (entry.tag) {
            case Tag::base_type:
            case Tag::pointer_type:
            case Tag::reference_type:
            case Tag::rvalue_reference_type:
            case Tag::const_type:
            case Tag::volatile_type:
            case Tag::typedef_:
            case Tag::structure_type:
            case Tag::class_type:
            case Tag::union_type:
            case Tag::array_type:
            case Tag::enumeration_type:
                TRY(take_type(unit, i));
                break;
            case Tag::subprogram:
                TRY(take_function(unit, i, declared_names, file_indices));
                break;
            default:
                break;
            }
        }
        return {};
    }

    ErrorOr<void> take_type(Unit const& unit, size_t index)
    {
        auto const& entry = unit.entries[index];
        Type type;
        switch (entry.tag) {
        case Tag::base_type:
            type.kind = TypeKind::Base;
            break;
        case Tag::pointer_type:
            type.kind = TypeKind::Pointer;
            break;
        case Tag::reference_type:
        case Tag::rvalue_reference_type:
            type.kind = TypeKind::Reference;
            break;
        case Tag::const_type:
            type.kind = TypeKind::Const;
            break;
        case Tag::volatile_type:
            type.kind = TypeKind::Volatile;
            break;
        case Tag::typedef_:
            type.kind = TypeKind::Typedef;
            break;
        case Tag::array_type:
            type.kind = TypeKind::Array;
            break;
        case Tag::enumeration_type:
            type.kind = TypeKind::Enumeration;
            break;
        default:
            type.kind = TypeKind::Structure;
            break;
        }
        type.name = copy(string(entry, Attribute::name, unit));
        type.size = number(entry, Attribute::byte_size).value_or(0);
        type.encoding = static_cast<Encoding>(number(entry, Attribute::encoding).value_or(0));
        Pending pending;
        pending.target = number(entry, Attribute::type);
        // A structure's members, and an array's length: the entries just inside it.
        for (size_t i = index + 1; i < unit.entries.size() && unit.entries[i].depth > entry.depth; ++i) {
            auto const& child = unit.entries[i];
            if (child.depth != entry.depth + 1)
                continue;
            if (child.tag == Tag::member) {
                Member member;
                member.name = copy(string(child, Attribute::name, unit));
                member.offset = number(child, Attribute::data_member_location).value_or(0);
                TRY(type.members.try_append(move(member)));
                TRY(pending.member_types.try_append(number(child, Attribute::type)));
            } else if (child.tag == Tag::subrange_type) {
                if (auto const count = number(child, Attribute::count); count.has_value())
                    type.count = count;
                else if (auto const upper = number(child, Attribute::upper_bound); upper.has_value())
                    type.count = upper.value() + 1;
            }
        }
        u32 const at = static_cast<u32>(m_info.m_types.size());
        TRY(m_type_at.try_set(entry.offset, at));
        TRY(m_info.m_types.try_append(move(type)));
        TRY(m_pending.try_append(move(pending)));
        return {};
    }

    ErrorOr<void> take_function(Unit const& unit, size_t index, HashMap<u64, StringView> const& declared_names, Vector<u32> const& file_indices)
    {
        auto const& entry = unit.entries[index];
        auto const* low = entry.get(Attribute::low_pc);
        auto const* high = entry.get(Attribute::high_pc);
        // Only those there's code for: a declaration has none.
        if (!low || !high)
            return {};
        Function function;
        function.low_pc = address_of(*low, unit, m_sections);
        function.high_pc = is_address_form(high->form) ? address_of(*high, unit, m_sections) : function.low_pc + high->number;
        auto name = string(entry, Attribute::name, unit);
        if (name.is_empty()) {
            if (auto const specification = number(entry, Attribute::specification); specification.has_value()) {
                if (auto const* declared = declared_names.get(specification.value()))
                    name = *declared;
            }
        }
        function.name = copy(name);
        if (auto const* frame_base = entry.get(Attribute::frame_base))
            TRY(append_bytes(function.frame_base, frame_base->block));
        function.declared.line = static_cast<u32>(number(entry, Attribute::decl_line).value_or(0));
        if (auto const file = number(entry, Attribute::decl_file); file.has_value() && file.value() < file_indices.size())
            function.declared.file = copy(m_info.m_files[file_indices[file.value()]].view());

        Vector<Optional<u64>> variable_types;
        for (size_t i = index + 1; i < unit.entries.size() && unit.entries[i].depth > entry.depth; ++i) {
            auto const& child = unit.entries[i];
            if (child.tag != Tag::variable && child.tag != Tag::formal_parameter)
                continue;
            // Not what's in a function inlined into this one: that's that function's.
            bool inside_inlined = false;
            for (size_t j = index + 1; j < i; ++j) {
                if (unit.entries[j].tag == Tag::inlined_subroutine && unit.entries[j].depth < child.depth)
                    inside_inlined = true;
            }
            if (inside_inlined)
                continue;
            Variable variable;
            variable.name = copy(string(child, Attribute::name, unit));
            variable.is_parameter = child.tag == Tag::formal_parameter;
            variable.line = static_cast<u32>(number(child, Attribute::decl_line).value_or(0));
            if (auto const* location = child.get(Attribute::location); location && !location->block.is_empty())
                TRY(append_bytes(variable.location, location->block));
            TRY(function.variables.try_append(move(variable)));
            TRY(variable_types.try_append(number(child, Attribute::type)));
        }
        // Parameters first.
        Vector<Variable> ordered;
        Vector<Optional<u64>> ordered_types;
        for (int parameters = 1; parameters >= 0; --parameters) {
            for (size_t i = 0; i < function.variables.size(); ++i) {
                if (function.variables[i].is_parameter == (parameters == 1)) {
                    TRY(ordered.try_append(function.variables[i]));
                    TRY(ordered_types.try_append(variable_types[i]));
                }
            }
        }
        function.variables = move(ordered);
        TRY(m_function_types.try_append(move(ordered_types)));
        TRY(m_info.m_functions.try_append(move(function)));
        return {};
    }

    ErrorOr<void> resolve_types()
    {
        auto index_of = [&](Optional<u64> offset) -> Optional<u32> {
            if (!offset.has_value())
                return {};
            if (auto const* index = m_type_at.get(offset.value()))
                return *index;
            return {};
        };
        for (size_t i = 0; i < m_info.m_types.size(); ++i) {
            auto& type = m_info.m_types[i];
            type.target = index_of(m_pending[i].target);
            for (size_t j = 0; j < type.members.size(); ++j)
                type.members[j].type = index_of(m_pending[i].member_types[j]);
        }
        for (size_t i = 0; i < m_info.m_functions.size(); ++i) {
            auto& function = m_info.m_functions[i];
            for (size_t j = 0; j < function.variables.size(); ++j)
                function.variables[j].type = index_of(m_function_types[i][j]);
        }
        return {};
    }

    ErrorOr<void> read_line_program(u64 offset, StringView comp_dir, Unit const& unit, Vector<u32>& file_indices);

    void sort_rows()
    {
        auto& rows = m_info.m_rows;
        auto& order = m_info.m_rows_by_address;
        order.clear();
        for (u32 i = 0; i < rows.size(); ++i)
            order.append(i);
        quick_sort(order.span(), [&](u32 a, u32 b) {
            if (rows[a].address != rows[b].address)
                return rows[a].address < rows[b].address;
            // Where a sequence ends and the next begins at one address, the beginning is what's there.
            return rows[a].end_of_sequence && !rows[b].end_of_sequence;
        });
    }

    struct Pending {
        Optional<u64> target;
        Vector<Optional<u64>> member_types;
    };

    DebugInfo& m_info;
    Sections const& m_sections;
    HashMap<u64, u32> m_type_at;
    Vector<Pending> m_pending;
    Vector<Vector<Optional<u64>>> m_function_types;
};

ErrorOr<void> Loader::read_line_program(u64 offset, StringView comp_dir, Unit const& unit, Vector<u32>& file_indices)
{
    LineSections sections { m_sections.line, m_sections.str, m_sections.line_str };
    return Debug::read_line_program(sections, offset, comp_dir, unit.address_size, m_info.m_rows, m_info.m_files, file_indices);
}

ErrorOr<NonnullOwnPtr<DebugInfo>> DebugInfo::load(ReadonlyBytes elf_file)
{
    auto image = TRY(ELF::Image::parse(elf_file));
    Sections sections;
    auto const info = image.section(".debug_info"_sv);
    auto const abbrev = image.section(".debug_abbrev"_sv);
    if (!info.has_value() || !abbrev.has_value())
        return Error::from_string_literal("DWARF: the file has no debug information");
    sections.info = info.value();
    sections.abbrev = abbrev.value();
    sections.str = image.section(".debug_str"_sv).value_or(ReadonlyBytes {});
    sections.line = image.section(".debug_line"_sv).value_or(ReadonlyBytes {});
    sections.line_str = image.section(".debug_line_str"_sv).value_or(ReadonlyBytes {});
    sections.str_offsets = image.section(".debug_str_offsets"_sv).value_or(ReadonlyBytes {});
    sections.addr = image.section(".debug_addr"_sv).value_or(ReadonlyBytes {});
    auto info_object = adopt_own(*new DebugInfo);
    Loader loader(*info_object, sections);
    TRY(loader.load());
    return info_object;
}

Function const* DebugInfo::function_at(u64 address) const
{
    for (auto const& function : m_functions) {
        if (function.contains(address))
            return &function;
    }
    return nullptr;
}

Function const* DebugInfo::function_named(StringView name) const
{
    for (auto const& function : m_functions) {
        if (function.name.view() == name)
            return &function;
    }
    return nullptr;
}

Optional<SourceLocation> DebugInfo::location_of(u64 address) const
{
    // The last row at or before it: its line goes on until the next row's address.
    size_t low = 0, high = m_rows_by_address.size();
    while (low < high) {
        size_t const middle = (low + high) / 2;
        if (m_rows[m_rows_by_address[middle]].address <= address)
            low = middle + 1;
        else
            high = middle;
    }
    if (low == 0)
        return {};
    auto const& row = m_rows[m_rows_by_address[low - 1]];
    // An address at or past a sequence's end is in none.
    if (row.end_of_sequence || row.line == 0)
        return {};
    SourceLocation location;
    location.file = MUST(String::from_view(row.file < m_files.size() ? m_files[row.file].view() : StringView {}));
    location.line = row.line;
    location.column = row.column;
    return location;
}

Optional<u64> DebugInfo::address_of(StringView file, u32 line) const
{
    Optional<u64> lowest;
    for (auto const& row : m_rows) {
        if (row.end_of_sequence || !row.is_statement || row.line != line || row.file >= m_files.size())
            continue;
        auto const path = m_files[row.file].view();
        bool const same_file = path == file || (path.ends_with(file) && path.length() > file.length() && path[path.length() - file.length() - 1] == '/');
        if (!same_file)
            continue;
        if (!lowest.has_value() || row.address < lowest.value())
            lowest = row.address;
    }
    return lowest;
}

String DebugInfo::type_name(Optional<u32> index) const
{
    if (!index.has_value())
        return MUST(String::from_view("void"_sv));
    auto const* type = this->type(index.value());
    if (!type)
        return MUST(String::from_view("?"_sv));
    StringBuilder name;
    switch (type->kind) {
    case TypeKind::Pointer:
        name.append(type_name(type->target).view());
        name.append(" *"_sv);
        break;
    case TypeKind::Reference:
        name.append(type_name(type->target).view());
        name.append(" &"_sv);
        break;
    case TypeKind::Const:
        name.append(type_name(type->target).view());
        name.append(" const"_sv);
        break;
    case TypeKind::Volatile:
        name.append(type_name(type->target).view());
        name.append(" volatile"_sv);
        break;
    case TypeKind::Array:
        name.appendff("{}[{}]", type_name(type->target).view(), type->count.value_or(0));
        break;
    default:
        name.append(type->name.is_empty() ? "(anonymous)"_sv : type->name.view());
        break;
    }
    return MUST(name.to_string());
}

}

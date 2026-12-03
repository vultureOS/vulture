/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/HashMap.h>
#include <LibBase/OwnPtr.h>
#include <LibBase/Optional.h>
#include <LibBase/String.h>
#include <LibBase/Vector.h>

// What a program's DWARF says of it (versions 4 and 5, as clang writes them): which function and line an address is in,
// where a line's code begins, and each function's variables, where they're kept and of what type. Read from the
// program, or, as a Mac has it, from PROGRAM.dSYM/Contents/Resources/DWARF/PROGRAM beside it.

namespace Debug {

struct SourceLocation {
    String file;
    u32 line { 0 };
    u32 column { 0 };
};

enum class TypeKind : u8 {
    Base,
    Pointer,
    Reference,
    Const,
    Volatile,
    Typedef,
    Structure,
    Array,
    Enumeration,
    Unknown,
};

// DW_ATE_*: how a base type's bits are to be read.
enum class Encoding : u8 {
    Other = 0,
    Address = 0x1,
    Boolean = 0x2,
    Float = 0x4,
    Signed = 0x5,
    SignedChar = 0x6,
    Unsigned = 0x7,
    UnsignedChar = 0x8,
};

struct Member {
    String name;
    Optional<u32> type;
    u64 offset { 0 };
};

struct Type {
    TypeKind kind { TypeKind::Unknown };
    String name;
    u64 size { 0 };
    Encoding encoding { Encoding::Other };
    // What it points to, is a name for, is a const of, or is an array of.
    Optional<u32> target;
    Vector<Member> members;
    // Of an array's elements, if it says.
    Optional<u64> count;
};

struct Variable {
    String name;
    Optional<u32> type;
    // A DWARF expression for where it is (DW_AT_location), when it's an exprloc.
    Vector<u8> location;
    bool is_parameter { false };
    u32 line { 0 };
};

struct Function {
    String name;
    u64 low_pc { 0 };
    u64 high_pc { 0 };
    Vector<u8> frame_base;
    // Parameters first, in order, then what's declared in it, nested blocks' too.
    Vector<Variable> variables;
    SourceLocation declared;

    [[nodiscard]] bool contains(u64 address) const { return address >= low_pc && address < high_pc; }
};

class DebugInfo {
public:
    // From an ELF file's bytes, which must stay alive as long as this does.
    [[nodiscard]] static ErrorOr<NonnullOwnPtr<DebugInfo>> load(ReadonlyBytes elf_file);

    [[nodiscard]] Span<Function const> functions() const { return m_functions.span(); }
    [[nodiscard]] Function const* function_at(u64 address) const;
    [[nodiscard]] Function const* function_named(StringView) const;

    // The line an instruction is on (addresses as they are in the file: add the slide for a running program).
    [[nodiscard]] Optional<SourceLocation> location_of(u64 address) const;
    // Where a line's code begins: the lowest address of a row that's a statement on it, in a file whose path ends with
    // `file` (so "main.cpp" will do).
    [[nodiscard]] Optional<u64> address_of(StringView file, u32 line) const;

    [[nodiscard]] Type const* type(u32 index) const { return index < m_types.size() ? &m_types[index] : nullptr; }
    // As it would be written in C: "int", "char const *", "Point".
    [[nodiscard]] String type_name(Optional<u32> index) const;

    struct Row {
        u64 address { 0 };
        u32 file { 0 };
        u32 line { 0 };
        u32 column { 0 };
        bool is_statement { false };
        bool end_of_sequence { false };
    };

private:
    friend class Loader;
    DebugInfo() = default;

    Vector<Function> m_functions;
    Vector<Type> m_types;
    // Every unit's line table, each sequence in order, and their files by full path.
    Vector<Row> m_rows;
    Vector<String> m_files;
    // m_rows' indices, by address.
    Vector<u32> m_rows_by_address;
};

}

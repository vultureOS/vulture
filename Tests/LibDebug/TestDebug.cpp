/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibDebug/Expression.h>
#include <LibDebug/LineProgram.h>
#include <LibDebug/Reader.h>
#include <LibTest/TestCase.h>

// LibDebug's pieces, on bytes made here: LEB128 and the rest of reading, where a variable is from its expression, and a
// line table, all as DWARF 5 has them. Tests/Userland/dwarf.cpp reads a real program's.

namespace {

ReadonlyBytes bytes_of(Vector<u8> const& bytes)
{
    return { bytes.data(), bytes.size() };
}

}

TEST_CASE(numbers_and_strings_are_read_as_dwarf_writes_them)
{
    Vector<u8> bytes;
    u8 const values1[] = { 0xe5, 0x8e, 0x26, 0x7f, 0x80, 0x7f, 0x34, 0x12, 0x68, 0x69, 0 };
    for (u8 byte : values1)
        bytes.append(byte);
    Debug::Reader reader(bytes_of(bytes));
    EXPECT_EQ(reader.read_uleb(), 624485ull);
    EXPECT_EQ(reader.read_sleb(), -1ll);
    EXPECT_EQ(reader.read_sleb(), -128ll);
    EXPECT_EQ(reader.read_u16(), 0x1234u);
    EXPECT(reader.read_cstring() == "hi"_sv);
    EXPECT(reader.at_end());
    EXPECT(!reader.failed());
    // Past the end: nothing, and it says so.
    EXPECT_EQ(reader.read_u32(), 0u);
    EXPECT(reader.failed());
}

TEST_CASE(a_string_with_no_end_is_a_failure)
{
    Vector<u8> bytes;
    u8 const values2[] = { 0x6e, 0x6f };
    for (u8 byte : values2)
        bytes.append(byte);
    Debug::Reader reader(bytes_of(bytes));
    EXPECT(reader.read_cstring().is_empty());
    EXPECT(reader.failed());
}

TEST_CASE(a_variable_is_where_its_expression_says)
{
    Debug::ExpressionContext context;
    context.read_register = [](u32 number) -> Optional<u64> {
        if (number == 29)
            return static_cast<u64>(0x7000);
        if (number == 31)
            return static_cast<u64>(0x6f00);
        return {};
    };
    context.read_memory = [](u64 address) -> Optional<u64> {
        if (address == 0x6f10)
            return static_cast<u64>(0x4242);
        return {};
    };
    context.canonical_frame_address = static_cast<u64>(0x7010);

    // DW_OP_reg29, as a frame base is: what's in x29.
    Vector<u8> frame_base;
    frame_base.append(0x6d);
    auto const base = Debug::evaluate_frame_base(bytes_of(frame_base), context);
    EXPECT(!base.is_error());
    context.frame_base = base.value();
    EXPECT_EQ(context.frame_base.value(), 0x7000ull);

    // DW_OP_fbreg -20: in memory, below the frame base.
    Vector<u8> local;
    local.append(0x91);
    local.append(0x6c);
    auto const in_memory = Debug::evaluate_location(bytes_of(local), context);
    EXPECT(!in_memory.is_error() && in_memory.value().kind == Debug::LocationKind::Memory);
    EXPECT_EQ(in_memory.value().value, 0x7000ull - 20);

    // DW_OP_breg31 +16, DW_OP_deref: an address kept at sp+16.
    Vector<u8> pointer;
    pointer.append(0x8f);
    pointer.append(0x10);
    pointer.append(0x06);
    auto const through = Debug::evaluate_location(bytes_of(pointer), context);
    EXPECT(!through.is_error());
    EXPECT_EQ(through.value().value, 0x4242ull);

    // DW_OP_reg0: in x0 itself.
    Vector<u8> in_register;
    in_register.append(0x50);
    auto const in_x0 = Debug::evaluate_location(bytes_of(in_register), context);
    EXPECT(!in_x0.is_error() && in_x0.value().kind == Debug::LocationKind::Register && in_x0.value().value == 0);

    // DW_OP_lit7, DW_OP_stack_value: nowhere, just 7.
    Vector<u8> constant;
    constant.append(0x37);
    constant.append(0x9f);
    auto const seven = Debug::evaluate_location(bytes_of(constant), context);
    EXPECT(!seven.is_error() && seven.value().kind == Debug::LocationKind::Value && seven.value().value == 7);

    // DW_OP_call_frame_cfa, DW_OP_consts -8, DW_OP_plus.
    Vector<u8> from_cfa;
    u8 const values3[] = { 0x9c, 0x11, 0x78, 0x22 };
    for (u8 byte : values3)
        from_cfa.append(byte);
    auto const cfa = Debug::evaluate_location(bytes_of(from_cfa), context);
    EXPECT(!cfa.is_error());
    EXPECT_EQ(cfa.value().value, 0x7008ull);

    // A register that can't be read, and an operation that isn't known, are errors, not guesses.
    Vector<u8> unknown_register;
    unknown_register.append(0x72);
    unknown_register.append(0x00);
    EXPECT(Debug::evaluate_location(bytes_of(unknown_register), context).is_error());
    Vector<u8> unknown_operation;
    unknown_operation.append(0xe0);
    EXPECT(Debug::evaluate_location(bytes_of(unknown_operation), context).is_error());
}

namespace {

// A line table, as DWARF 5 lays one out, around `program`.
Vector<u8> line_table(Vector<u8> const& program)
{
    Vector<u8> header;
    auto byte = [&](u8 value) { header.append(value); };
    auto string = [&](StringView text) {
        for (char c : text)
            header.append(static_cast<u8>(c));
        header.append(0);
    };
    byte(4);    // minimum_instruction_length
    byte(1);    // maximum_operations_per_instruction
    byte(1);    // default_is_stmt
    byte(0xfb); // line_base: -5
    byte(14);   // line_range
    byte(13);   // opcode_base
    u8 const values4[] = { 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1 };
    for (u8 length : values4)
        byte(length);
    byte(1); // directory formats: path, as a string
    byte(1);
    byte(0x08);
    byte(2); // directories
    string("/src"_sv);
    string("lib"_sv);
    byte(2); // file formats: path as a string, directory as a udata
    byte(1);
    byte(0x08);
    byte(2);
    byte(0x0f);
    byte(2); // files
    string("main.cpp"_sv);
    byte(0);
    string("util.h"_sv);
    byte(1);

    Vector<u8> table;
    auto put32 = [&](u32 value) {
        for (int i = 0; i < 4; ++i)
            table.append(static_cast<u8>(value >> (8 * i)));
    };
    u32 const after_length = 2 + 1 + 1 + 4 + static_cast<u32>(header.size() + program.size());
    put32(after_length);
    table.append(5); // version
    table.append(0);
    table.append(8); // address_size
    table.append(0); // segment_selector_size
    put32(static_cast<u32>(header.size()));
    for (u8 value : header)
        table.append(value);
    for (u8 value : program)
        table.append(value);
    return table;
}

}

TEST_CASE(a_line_table_says_which_line_each_address_is_on)
{
    u8 const instructions[] = {
        0x00, 9, 0x02, 0x00, 0x10, 0, 0, 0, 0, 0, 0, // set_address 0x1000
        0x04, 0,                                    // set_file 0 (main.cpp)
        0x03, 9,                                    // advance_line 9: line 10
        0x01,                                       // copy
        33,                                         // special: +4 bytes, +1 line
        0x04, 1,                                    // set_file 1 (util.h)
        48,                                         // special: +8 bytes, +2 lines
        0x02, 2,                                    // advance_pc 2 instructions
        0x00, 1, 0x01,                              // end_sequence
    };
    Vector<u8> program;
    for (u8 value : instructions)
        program.append(value);
    auto const table = line_table(program);
    Debug::LineSections sections { bytes_of(table), {}, {} };
    Vector<Debug::DebugInfo::Row> rows;
    Vector<String> files;
    Vector<u32> file_indices;
    auto const result = Debug::read_line_program(sections, 0, "/src"_sv, 8, rows, files, file_indices);
    EXPECT(!result.is_error());
    EXPECT_EQ(rows.size(), 4u);
    EXPECT_EQ(file_indices.size(), 2u);
    if (rows.size() != 4 || file_indices.size() != 2)
        return;
    EXPECT(files[file_indices[0]].view() == "/src/main.cpp"_sv);
    EXPECT(files[file_indices[1]].view() == "/src/lib/util.h"_sv);
    EXPECT_EQ(rows[0].address, 0x1000ull);
    EXPECT_EQ(rows[0].line, 10u);
    EXPECT_EQ(rows[0].file, file_indices[0]);
    EXPECT_EQ(rows[1].address, 0x1004ull);
    EXPECT_EQ(rows[1].line, 11u);
    EXPECT_EQ(rows[2].address, 0x100cull);
    EXPECT_EQ(rows[2].line, 13u);
    EXPECT_EQ(rows[2].file, file_indices[1]);
    EXPECT_EQ(rows[3].address, 0x1014ull);
    EXPECT(rows[3].end_of_sequence);
}

TEST_CASE(a_line_table_that_runs_off_the_end_is_refused)
{
    Vector<u8> program;
    u8 const values5[] = { 0x00, 9, 0x02, 0x00, 0x10 };
    for (u8 value : values5)
        program.append(value);
    auto table = line_table(program);
    Debug::LineSections sections { bytes_of(table), {}, {} };
    Vector<Debug::DebugInfo::Row> rows;
    Vector<String> files;
    Vector<u32> file_indices;
    EXPECT(Debug::read_line_program(sections, 0, "/src"_sv, 8, rows, files, file_indices).is_error());
}

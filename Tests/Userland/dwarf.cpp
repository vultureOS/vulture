/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibDebug/DebugInfo.h>
#include <LibDebug/Expression.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// LibDebug on a real program's DWARF: /usr/tests/debuggee's, in debuggee.dSYM beside it, as a Mac keeps it. Which
// function and line each address is in, where a line's code begins, its functions' variables, their types, and where
// they are; and that the program itself, stripped, has none.

namespace {

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            fprintf(stderr, "dwarf: line %d: %s\n", __LINE__, #condition);  \
            exit(1);                                                        \
        }                                                                   \
    } while (0)

constexpr char const* program = "/usr/tests/debuggee";
constexpr char const* symbols = "/usr/tests/debuggee.dSYM/Contents/Resources/DWARF/debuggee";

// The whole file, in memory that's 16-byte aligned, as malloc's is.
ReadonlyBytes read_whole(char const* path)
{
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    struct stat information;
    CHECK(fstat(fd, &information) == 0);
    auto* bytes = static_cast<u8*>(malloc(static_cast<size_t>(information.st_size)));
    CHECK(bytes != nullptr);
    size_t got = 0;
    while (got < static_cast<size_t>(information.st_size)) {
        ssize_t const now = read(fd, bytes + got, static_cast<size_t>(information.st_size) - got);
        CHECK(now > 0);
        got += static_cast<size_t>(now);
    }
    close(fd);
    return { bytes, got };
}

Debug::Variable const* variable(Debug::Function const& function, StringView name)
{
    for (auto const& variable : function.variables) {
        if (variable.name.view() == name)
            return &variable;
    }
    return nullptr;
}

}

int main()
{
    // Stripped: nothing to say, and it says so.
    CHECK(Debug::DebugInfo::load(read_whole(program)).is_error());
    printf("dwarf: the program itself has no debug information\n");

    auto loaded = Debug::DebugInfo::load(read_whole(symbols));
    if (loaded.is_error()) {
        fprintf(stderr, "dwarf: %s\n", loaded.error().string_literal().characters_without_null_termination());
        return 1;
    }
    auto& info = *loaded.value();

    auto const* add = info.function_named("add_numbers"_sv);
    CHECK(add != nullptr);
    CHECK(add->low_pc < add->high_pc);
    CHECK(add->declared.file.view().ends_with("debuggee.cpp"_sv));
    CHECK(add->declared.line > 0);
    CHECK(!add->frame_base.is_empty());
    CHECK(info.function_at(add->low_pc) == add);
    CHECK(info.function_at(add->high_pc - 1) == add);
    printf("dwarf: add_numbers is at %#llx to %#llx, from line %u\n", static_cast<unsigned long long>(add->low_pc), static_cast<unsigned long long>(add->high_pc), add->declared.line);

    // Its first instruction is on the line it's declared on, or the next, where its brace is (as llvm-dwarfdump says
    // too), and that line's code begins there.
    auto const first = info.location_of(add->low_pc);
    CHECK(first.has_value());
    CHECK(first->line == add->declared.line || first->line == add->declared.line + 1);
    CHECK(first->file.view().ends_with("debuggee.cpp"_sv));
    auto const start = info.address_of("debuggee.cpp"_sv, first->line);
    CHECK(start.has_value() && start.value() == add->low_pc);
    printf("dwarf: its first line, %u, begins at its first instruction\n", first->line);

    // Its parameters, in order, then what's declared in it.
    CHECK(add->variables.size() == 3);
    CHECK(add->variables[0].name.view() == "left"_sv && add->variables[0].is_parameter);
    CHECK(add->variables[1].name.view() == "right"_sv && add->variables[1].is_parameter);
    CHECK(add->variables[2].name.view() == "sum"_sv && !add->variables[2].is_parameter);
    for (auto const& each : add->variables)
        CHECK(info.type_name(each.type).view() == "int"_sv);
    printf("dwarf: left, right and sum are ints\n");

    // Where they are: at -O0, each is in memory, at some way from the frame's base.
    Debug::ExpressionContext context;
    context.read_register = [](u32 number) -> Optional<u64> {
        // AArch64's x29, x86-64's rbp: what a function's frame base is said to be.
        if (number == 29 || number == 6)
            return static_cast<u64>(0x10000);
        if (number == 31 || number == 7)
            return static_cast<u64>(0xff00);
        return {};
    };
    context.canonical_frame_address = static_cast<u64>(0x10010);
    auto const base = Debug::evaluate_frame_base(add->frame_base.span(), context);
    CHECK(!base.is_error());
    context.frame_base = base.value();
    for (auto const& each : add->variables) {
        CHECK(!each.location.is_empty());
        auto const where = Debug::evaluate_location(each.location.span(), context);
        CHECK(!where.is_error());
        CHECK(where.value().kind == Debug::LocationKind::Memory);
        CHECK(where.value().value > 0xf000 && where.value().value < 0x11000);
    }
    printf("dwarf: and each is in memory, in the frame\n");

    // A structure, and a pointer to a const one.
    auto const* make = info.function_named("make_point"_sv);
    CHECK(make != nullptr);
    auto const* point = variable(*make, "point"_sv);
    CHECK(point != nullptr && point->type.has_value());
    auto const* point_type = info.type(point->type.value());
    CHECK(point_type != nullptr && point_type->kind == Debug::TypeKind::Structure);
    CHECK(point_type->name.view() == "Point"_sv);
    CHECK(point_type->size == 8);
    CHECK(point_type->members.size() == 2);
    CHECK(point_type->members[0].name.view() == "x"_sv && point_type->members[0].offset == 0);
    CHECK(point_type->members[1].name.view() == "y"_sv && point_type->members[1].offset == 4);
    auto const* distance = info.function_named("distance_squared"_sv);
    CHECK(distance != nullptr);
    auto const* parameter = variable(*distance, "point"_sv);
    CHECK(parameter != nullptr);
    CHECK(info.type_name(parameter->type).view() == "Point const *"_sv);
    printf("dwarf: Point is { int x; int y; }, and distance_squared takes a Point const *\n");

    // The line that crashes, two below crash_here's own: there's code for it, inside crash_here.
    auto const* crash = info.function_named("crash_here"_sv);
    CHECK(crash != nullptr);
    auto const crash_line = info.address_of("debuggee.cpp"_sv, crash->declared.line + 2);
    CHECK(crash_line.has_value() && crash->contains(crash_line.value()));
    auto const back = info.location_of(crash_line.value());
    CHECK(back.has_value() && back->line == crash->declared.line + 2);
    CHECK(info.function_named("main"_sv) != nullptr);
    printf("dwarf: the line crash_here crashes on is at %#llx\n", static_cast<unsigned long long>(crash_line.value()));

    printf("dwarf: PASS\n");
    return 0;
}

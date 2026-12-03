/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/Function.h>
#include <LibBase/Optional.h>
#include <LibBase/Span.h>

// Where a variable is, from its DWARF expression (DW_AT_location) and what's in a stopped program: an address in its
// memory, one of its registers, or, for something kept nowhere, the value itself. What's understood is what a compiler
// writes for a function's own variables and parameters, not the pieces of something split over several places.

namespace Debug {

struct ExpressionContext {
    // By DWARF's numbers for them: on AArch64, x0 to x30 are 0 to 30 and sp is 31; on x86-64, rbp is 6 and rsp 7.
    ::Base::Function<Optional<u64>(u32)> read_register;
    // Eight bytes at an address.
    ::Base::Function<Optional<u64>(u64)> read_memory;
    // The function's frame base (its DW_AT_frame_base, worked out) and its canonical frame address.
    Optional<u64> frame_base;
    Optional<u64> canonical_frame_address;
};

enum class LocationKind : u8 {
    Memory,
    Register,
    Value,
};

struct Location {
    LocationKind kind { LocationKind::Memory };
    // An address, a register's number, or the value, as `kind` says.
    u64 value { 0 };
};

[[nodiscard]] ErrorOr<Location> evaluate_location(ReadonlyBytes expression, ExpressionContext const&);

// A function's frame base: what its DW_AT_frame_base says, read (DW_OP_reg29 is what's in x29).
[[nodiscard]] ErrorOr<u64> evaluate_frame_base(ReadonlyBytes expression, ExpressionContext const&);

}

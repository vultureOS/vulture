/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "Expression.h"
#include "Reader.h"
#include <LibBase/Vector.h>

namespace Debug {

namespace {

// DW_OP_* (DWARF 5, 7.7.1), as many as a function's own variables are described with.
constexpr u8 op_addr = 0x03, op_deref = 0x06, op_const1u = 0x08, op_const1s = 0x09, op_const2u = 0x0a, op_const2s = 0x0b,
             op_const4u = 0x0c, op_const4s = 0x0d, op_const8u = 0x0e, op_const8s = 0x0f, op_constu = 0x10, op_consts = 0x11,
             op_dup = 0x12, op_drop = 0x13, op_over = 0x14, op_swap = 0x16, op_minus = 0x1c, op_plus = 0x22,
             op_plus_uconst = 0x23, op_lit0 = 0x30, op_lit31 = 0x4f, op_reg0 = 0x50, op_reg31 = 0x6f, op_breg0 = 0x70,
             op_breg31 = 0x8f, op_regx = 0x90, op_fbreg = 0x91, op_bregx = 0x92, op_call_frame_cfa = 0x9c,
             op_stack_value = 0x9f;

}

ErrorOr<Location> evaluate_location(ReadonlyBytes expression, ExpressionContext const& context)
{
    if (expression.is_empty())
        return Error::from_string_literal("DWARF: nowhere: the expression is empty");
    Vector<u64> stack;
    Reader reader(expression);
    auto pop = [&]() -> ErrorOr<u64> {
        if (stack.is_empty())
            return Error::from_string_literal("DWARF: an expression takes more than it has");
        return stack.take_last();
    };
    auto register_value = [&](u32 number) -> ErrorOr<u64> {
        auto value = context.read_register ? context.read_register(number) : Optional<u64> {};
        if (!value.has_value())
            return Error::from_string_literal("DWARF: an expression needs a register that can't be read");
        return value.value();
    };
    while (!reader.at_end()) {
        u8 const op = reader.read_u8();
        if (op >= op_lit0 && op <= op_lit31) {
            TRY(stack.try_append(static_cast<u64>(op - op_lit0)));
            continue;
        }
        // In a register: that's where it is, and nothing more's to be done.
        if (op >= op_reg0 && op <= op_reg31) {
            if (!reader.at_end())
                return Error::from_string_literal("DWARF: something in several places isn't understood");
            return Location { LocationKind::Register, static_cast<u64>(op - op_reg0) };
        }
        if (op >= op_breg0 && op <= op_breg31) {
            i64 const offset = reader.read_sleb();
            TRY(stack.try_append(TRY(register_value(op - op_breg0)) + static_cast<u64>(offset)));
            continue;
        }
        switch (op) {
        case op_addr:
            TRY(stack.try_append(reader.read_u64()));
            break;
        case op_deref: {
            u64 const address = TRY(pop());
            auto value = context.read_memory ? context.read_memory(address) : Optional<u64> {};
            if (!value.has_value())
                return Error::from_string_literal("DWARF: an expression reads memory that can't be read");
            TRY(stack.try_append(value.value()));
            break;
        }
        case op_const1u:
            TRY(stack.try_append(static_cast<u64>(reader.read_u8())));
            break;
        case op_const1s:
            TRY(stack.try_append(static_cast<u64>(static_cast<i64>(static_cast<i8>(reader.read_u8())))));
            break;
        case op_const2u:
            TRY(stack.try_append(static_cast<u64>(reader.read_u16())));
            break;
        case op_const2s:
            TRY(stack.try_append(static_cast<u64>(static_cast<i64>(static_cast<i16>(reader.read_u16())))));
            break;
        case op_const4u:
            TRY(stack.try_append(static_cast<u64>(reader.read_u32())));
            break;
        case op_const4s:
            TRY(stack.try_append(static_cast<u64>(static_cast<i64>(static_cast<i32>(reader.read_u32())))));
            break;
        case op_const8u:
        case op_const8s:
            TRY(stack.try_append(reader.read_u64()));
            break;
        case op_constu:
            TRY(stack.try_append(reader.read_uleb()));
            break;
        case op_consts:
            TRY(stack.try_append(static_cast<u64>(reader.read_sleb())));
            break;
        case op_dup: {
            u64 const top = TRY(pop());
            TRY(stack.try_append(top));
            TRY(stack.try_append(top));
            break;
        }
        case op_drop:
            (void)TRY(pop());
            break;
        case op_over: {
            if (stack.size() < 2)
                return Error::from_string_literal("DWARF: an expression takes more than it has");
            TRY(stack.try_append(stack[stack.size() - 2]));
            break;
        }
        case op_swap: {
            u64 const first = TRY(pop());
            u64 const second = TRY(pop());
            TRY(stack.try_append(first));
            TRY(stack.try_append(second));
            break;
        }
        case op_minus: {
            u64 const subtrahend = TRY(pop());
            u64 const minuend = TRY(pop());
            TRY(stack.try_append(minuend - subtrahend));
            break;
        }
        case op_plus: {
            u64 const a = TRY(pop());
            u64 const b = TRY(pop());
            TRY(stack.try_append(a + b));
            break;
        }
        case op_plus_uconst:
            TRY(stack.try_append(TRY(pop()) + reader.read_uleb()));
            break;
        case op_regx: {
            u64 const number = reader.read_uleb();
            if (!reader.at_end())
                return Error::from_string_literal("DWARF: something in several places isn't understood");
            return Location { LocationKind::Register, number };
        }
        case op_fbreg: {
            if (!context.frame_base.has_value())
                return Error::from_string_literal("DWARF: an expression needs the frame base, which isn't known");
            i64 const offset = reader.read_sleb();
            TRY(stack.try_append(context.frame_base.value() + static_cast<u64>(offset)));
            break;
        }
        case op_bregx: {
            u64 const number = reader.read_uleb();
            i64 const offset = reader.read_sleb();
            TRY(stack.try_append(TRY(register_value(static_cast<u32>(number))) + static_cast<u64>(offset)));
            break;
        }
        case op_call_frame_cfa:
            if (!context.canonical_frame_address.has_value())
                return Error::from_string_literal("DWARF: an expression needs the frame's address, which isn't known");
            TRY(stack.try_append(context.canonical_frame_address.value()));
            break;
        case op_stack_value:
            if (!reader.at_end())
                return Error::from_string_literal("DWARF: something in several places isn't understood");
            return Location { LocationKind::Value, TRY(pop()) };
        default:
            return Error::from_string_literal("DWARF: an expression uses an operation that isn't understood");
        }
        if (reader.failed())
            return Error::from_string_literal("DWARF: an expression runs off its end");
    }
    return Location { LocationKind::Memory, TRY(pop()) };
}

ErrorOr<u64> evaluate_frame_base(ReadonlyBytes expression, ExpressionContext const& context)
{
    auto const location = TRY(evaluate_location(expression, context));
    switch (location.kind) {
    case LocationKind::Register: {
        auto value = context.read_register ? context.read_register(static_cast<u32>(location.value)) : Optional<u64> {};
        if (!value.has_value())
            return Error::from_string_literal("DWARF: the frame base's register can't be read");
        return value.value();
    }
    case LocationKind::Memory:
    case LocationKind::Value:
        return location.value;
    }
    return location.value;
}

}

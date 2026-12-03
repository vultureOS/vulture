/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibBase/String.h>
#include <LibDebug/DebugInfo.h>
#include <LibDebug/Expression.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// vdb PROGRAM [ARGUMENTS...]: a debugger, with lldb's commands for the things it does. It reads the program's DWARF from
// PROGRAM.dSYM beside it, or from the program, and takes commands on its input:
//
//   run (r)                      start it, and go until something stops it
//   break NAME | FILE:LINE (b)   stop there (a function: after its prologue, at its first line of code)
//   continue (c)                 go on; a signal it was stopped by goes on to it
//   next (n)                     to the next line, over calls
//   bt                           the stack: each frame's function, file and line
//   frame variable (v)           the variables of the frame it's stopped in, by type
//   print NAME (p)               one of them
//   kill, quit (q)
//
// Stopped by a crash, it says where: the function, file and line, and the signal.

namespace {

using Debug::DebugInfo;

#if defined(__aarch64__)
constexpr u32 breakpoint_instruction = 0xd4200000; // brk #0
constexpr size_t breakpoint_size = 4;
#else
constexpr u32 breakpoint_instruction = 0xcc; // int3
constexpr size_t breakpoint_size = 1;
#endif

// A return address as saved, without the signature AArch64 can put in its top bits (as the kernel's backtraces strip
// it too).
constexpr u64 address_bits = 0x0000'ffff'ffff'ffff;

struct Breakpoint {
    u64 address { 0 };
    u32 original { 0 };
    bool inserted { false };
    bool temporary { false };
};

struct Debugger {
    char const* program { nullptr };
    char** arguments { nullptr };
    DebugInfo* info { nullptr };
    pid_t pid { 0 };
    u64 bias { 0 };
    vulture_thread_state state {};
    int stop_signal { 0 };
    Vector<Breakpoint> breakpoints;
};

Debugger s_debugger;

ReadonlyBytes read_whole(char const* path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return {};
    struct stat information;
    if (fstat(fd, &information) != 0 || information.st_size <= 0) {
        close(fd);
        return {};
    }
    auto* bytes = static_cast<u8*>(malloc(static_cast<size_t>(information.st_size)));
    size_t got = 0;
    while (bytes && got < static_cast<size_t>(information.st_size)) {
        ssize_t const now = read(fd, bytes + got, static_cast<size_t>(information.st_size) - got);
        if (now <= 0)
            break;
        got += static_cast<size_t>(now);
    }
    close(fd);
    return { bytes, got };
}

// PROGRAM.dSYM/Contents/Resources/DWARF/PROGRAM, as a Mac keeps it, or the program itself.
DebugInfo* load_debug_info(char const* program)
{
    char const* slash = strrchr(program, '/');
    char const* name = slash ? slash + 1 : program;
    char symbols[512];
    snprintf(symbols, sizeof(symbols), "%s.dSYM/Contents/Resources/DWARF/%s", program, name);
    char const* const places[] = { symbols, program };
    for (char const* path : places) {
        auto bytes = read_whole(path);
        if (bytes.is_empty())
            continue;
        auto loaded = DebugInfo::load(bytes);
        if (!loaded.is_error())
            return loaded.release_value().leak_ptr();
    }
    return nullptr;
}

bool transfer(u64 operation, u64 address, void* buffer, size_t length)
{
    vulture_ptrace_io io {};
    io.operation = operation;
    io.target_address = reinterpret_cast<void*>(address);
    io.local_address = buffer;
    io.length = length;
    return ptrace(VULTURE_PT_IO, s_debugger.pid, &io, 0) == 0 && io.length == length;
}

Optional<u64> read_u64(u64 address)
{
    u64 value = 0;
    if (!transfer(VULTURE_PTRACE_READ, address, &value, sizeof(value)))
        return {};
    return value;
}

u64 program_counter(vulture_thread_state const& state)
{
#if defined(__aarch64__)
    return state.pc;
#else
    return state.rip;
#endif
}

[[maybe_unused]] void set_program_counter(vulture_thread_state& state, u64 value)
{
#if defined(__aarch64__)
    state.pc = value;
#else
    state.rip = value;
#endif
}

u64 frame_pointer(vulture_thread_state const& state)
{
#if defined(__aarch64__)
    return state.x[29];
#else
    return state.rbp;
#endif
}

// By DWARF's numbers for them.
Optional<u64> dwarf_register(vulture_thread_state const& state, u32 number)
{
#if defined(__aarch64__)
    if (number <= 30)
        return static_cast<u64>(state.x[number]);
    if (number == 31)
        return static_cast<u64>(state.sp);
#else
    unsigned long long const in_order[] = { state.rax, state.rdx, state.rcx, state.rbx, state.rsi, state.rdi, state.rbp, state.rsp,
        state.r8, state.r9, state.r10, state.r11, state.r12, state.r13, state.r14, state.r15, state.rip };
    if (number < sizeof(in_order) / sizeof(in_order[0]))
        return static_cast<u64>(in_order[number]);
#endif
    return {};
}

bool insert(Breakpoint& breakpoint)
{
    if (breakpoint.inserted)
        return true;
    if (!transfer(VULTURE_PTRACE_READ, breakpoint.address, &breakpoint.original, breakpoint_size))
        return false;
    u32 instruction = breakpoint_instruction;
    if (!transfer(VULTURE_PTRACE_WRITE, breakpoint.address, &instruction, breakpoint_size))
        return false;
    breakpoint.inserted = true;
    return true;
}

void remove(Breakpoint& breakpoint)
{
    if (breakpoint.inserted && transfer(VULTURE_PTRACE_WRITE, breakpoint.address, &breakpoint.original, breakpoint_size))
        breakpoint.inserted = false;
}

Breakpoint* breakpoint_at(u64 address)
{
    for (auto& breakpoint : s_debugger.breakpoints) {
        if (breakpoint.address == address)
            return &breakpoint;
    }
    return nullptr;
}

void print_location(u64 address)
{
    auto const linked = address - s_debugger.bias;
    auto const* function = s_debugger.info ? s_debugger.info->function_at(linked) : nullptr;
    auto const where = s_debugger.info ? s_debugger.info->location_of(linked) : Optional<Debug::SourceLocation> {};
    printf("0x%llx", static_cast<unsigned long long>(address));
    if (function)
        printf(" %s", function->name.characters());
    if (where.has_value()) {
        auto const file = where->file.view();
        auto const slash = file.find_last('/');
        auto const name = slash.has_value() ? file.substring_view(slash.value() + 1) : file;
        printf(" at %.*s:%u", static_cast<int>(name.length()), name.characters_without_null_termination(), where->line);
    }
    printf("\n");
}

// Until it stops, ends or is killed: true if it's still there.
bool wait_for_it()
{
    int status = 0;
    if (waitpid(s_debugger.pid, &status, 0) != s_debugger.pid)
        return false;
    if (WIFEXITED(status)) {
        printf("Process %d exited with status = %d\n", s_debugger.pid, WEXITSTATUS(status));
        s_debugger.pid = 0;
        return false;
    }
    if (WIFSIGNALED(status)) {
        printf("Process %d was killed by signal %d\n", s_debugger.pid, WTERMSIG(status));
        s_debugger.pid = 0;
        return false;
    }
    s_debugger.stop_signal = WSTOPSIG(status);
    (void)ptrace(VULTURE_PT_GETREGS, s_debugger.pid, &s_debugger.state, 0);
#if !defined(__aarch64__)
    // Having done the int3, it's past it.
    if (s_debugger.stop_signal == SIGTRAP && breakpoint_at(program_counter(s_debugger.state) - 1)) {
        set_program_counter(s_debugger.state, program_counter(s_debugger.state) - 1);
        (void)ptrace(VULTURE_PT_SETREGS, s_debugger.pid, &s_debugger.state, 0);
    }
#endif
    return true;
}

void report_stop()
{
    u64 const pc = program_counter(s_debugger.state);
    if (s_debugger.stop_signal == SIGTRAP && breakpoint_at(pc)) {
        printf("Process %d stopped: breakpoint\n", s_debugger.pid);
    } else {
        int const signal = s_debugger.stop_signal;
        char const* name = signal == SIGSEGV ? "SIGSEGV" : signal == SIGBUS ? "SIGBUS" : signal == SIGILL ? "SIGILL" : signal == SIGABRT ? "SIGABRT" : "a signal";
        printf("Process %d stopped: %s (%d)\n", s_debugger.pid, name, signal);
    }
    printf("  frame #0: ");
    print_location(pc);
}

// One instruction, and back: over a breakpoint where it is, which is put back after.
bool step_instruction()
{
    auto* breakpoint = breakpoint_at(program_counter(s_debugger.state));
    if (breakpoint)
        remove(*breakpoint);
    bool const alive = ptrace(PT_STEP, s_debugger.pid, reinterpret_cast<void*>(1), 0) == 0 && wait_for_it();
    if (breakpoint && alive)
        (void)insert(*breakpoint);
    return alive;
}

bool resume()
{
    if (s_debugger.stop_signal == SIGTRAP && breakpoint_at(program_counter(s_debugger.state))) {
        if (!step_instruction())
            return false;
    }
    // A signal it was stopped by, other than a breakpoint's, is passed on: a crash is still a crash.
    int const passed = s_debugger.stop_signal == SIGTRAP || s_debugger.stop_signal == SIGSTOP ? 0 : s_debugger.stop_signal;
    if (ptrace(PT_CONTINUE, s_debugger.pid, reinterpret_cast<void*>(1), passed) != 0)
        return false;
    if (!wait_for_it())
        return false;
    // Done with a temporary one once it's been reached.
    for (size_t i = 0; i < s_debugger.breakpoints.size(); ++i) {
        auto& breakpoint = s_debugger.breakpoints[i];
        if (breakpoint.temporary && breakpoint.address == program_counter(s_debugger.state)) {
            remove(breakpoint);
            s_debugger.breakpoints.remove(i);
            break;
        }
    }
    return true;
}

Optional<u64> address_for(char const* where)
{
    if (!s_debugger.info)
        return {};
    StringView const text { where, strlen(where) };
    if (auto const colon = text.find_last(':'); colon.has_value()) {
        auto const line = text.substring_view(colon.value() + 1).to_number<unsigned>();
        if (!line.has_value())
            return {};
        auto const address = s_debugger.info->address_of(text.substring_view(0, colon.value()), line.value());
        if (!address.has_value())
            return {};
        return address.value() + s_debugger.bias;
    }
    auto const* function = s_debugger.info->function_named(text);
    if (!function)
        return {};
    // Past its prologue: its first line of code after the one it starts on.
    auto const first = s_debugger.info->location_of(function->low_pc);
    if (first.has_value()) {
        for (u32 line = first->line + 1; line < first->line + 64; ++line) {
            auto const address = s_debugger.info->address_of(first->file.view(), line);
            if (address.has_value() && function->contains(address.value()) && address.value() != function->low_pc)
                return address.value() + s_debugger.bias;
        }
    }
    return function->low_pc + s_debugger.bias;
}

void add_breakpoint(u64 address, bool temporary)
{
    if (breakpoint_at(address))
        return;
    Breakpoint breakpoint;
    breakpoint.address = address;
    breakpoint.temporary = temporary;
    s_debugger.breakpoints.append(breakpoint);
    if (s_debugger.pid)
        (void)insert(s_debugger.breakpoints.last());
}

bool start()
{
    pid_t const child = fork();
    if (child < 0)
        return false;
    if (child == 0) {
        ptrace(PT_TRACE_ME, 0, nullptr, 0);
        execv(s_debugger.program, s_debugger.arguments);
        _exit(127);
    }
    s_debugger.pid = child;
    if (!wait_for_it())
        return false;
    vulture_ptrace_images images {};
    if (ptrace(VULTURE_PT_IMAGES, child, &images, 0) == 0)
        s_debugger.bias = images.program_bias;
    // Breakpoints were set by the file's addresses: now they're where it's been put.
    for (auto& breakpoint : s_debugger.breakpoints)
        breakpoint.address += s_debugger.bias;
    printf("Process %d launched: '%s'\n", child, s_debugger.program);
    fflush(stdout);
    for (auto& breakpoint : s_debugger.breakpoints)
        (void)insert(breakpoint);
    return true;
}

// The value of something of this type at this address, as lldb writes it.
void print_value(Optional<u32> type_index, u64 address, int depth)
{
    auto const* type = type_index.has_value() ? s_debugger.info->type(type_index.value()) : nullptr;
    while (type && (type->kind == Debug::TypeKind::Typedef || type->kind == Debug::TypeKind::Const || type->kind == Debug::TypeKind::Volatile)) {
        type_index = type->target;
        type = type_index.has_value() ? s_debugger.info->type(type_index.value()) : nullptr;
    }
    if (!type) {
        printf("?");
        return;
    }
    u64 raw = 0;
    size_t const size = type->kind == Debug::TypeKind::Pointer || type->kind == Debug::TypeKind::Reference ? 8 : static_cast<size_t>(type->size);
    if (type->kind != Debug::TypeKind::Structure && type->kind != Debug::TypeKind::Array) {
        if (size == 0 || size > 8 || !transfer(VULTURE_PTRACE_READ, address, &raw, size)) {
            printf("<unreadable>");
            return;
        }
    }
    switch (type->kind) {
    case Debug::TypeKind::Pointer:
    case Debug::TypeKind::Reference:
        printf("0x%llx", static_cast<unsigned long long>(raw));
        return;
    case Debug::TypeKind::Enumeration:
        printf("%lld", static_cast<long long>(raw));
        return;
    case Debug::TypeKind::Base:
        switch (type->encoding) {
        case Debug::Encoding::Boolean:
            printf("%s", raw ? "true" : "false");
            return;
        case Debug::Encoding::Float:
            if (size == 4) {
                float value;
                memcpy(&value, &raw, 4);
                printf("%g", static_cast<double>(value));
            } else {
                double value;
                memcpy(&value, &raw, 8);
                printf("%g", value);
            }
            return;
        case Debug::Encoding::Signed:
        case Debug::Encoding::SignedChar: {
            unsigned const bits = static_cast<unsigned>(size * 8);
            i64 const value = static_cast<i64>(raw << (64 - bits)) >> (64 - bits);
            if (type->encoding == Debug::Encoding::SignedChar && value >= 32 && value < 127)
                printf("'%c'", static_cast<char>(value));
            else
                printf("%lld", static_cast<long long>(value));
            return;
        }
        default:
            printf("%llu", static_cast<unsigned long long>(raw));
            return;
        }
    case Debug::TypeKind::Structure: {
        if (depth > 3) {
            printf("{...}");
            return;
        }
        printf("{");
        for (size_t i = 0; i < type->members.size(); ++i) {
            printf("%s %s = ", i ? "," : "", type->members[i].name.characters());
            print_value(type->members[i].type, address + type->members[i].offset, depth + 1);
        }
        printf(" }");
        return;
    }
    case Debug::TypeKind::Array: {
        auto const* element = type->target.has_value() ? s_debugger.info->type(type->target.value()) : nullptr;
        u64 const count = type->count.value_or(0);
        printf("[");
        for (u64 i = 0; i < count && i < 8 && element; ++i) {
            printf("%s", i ? ", " : "");
            print_value(type->target, address + i * element->size, depth + 1);
        }
        printf("%s]", count > 8 ? ", ..." : "");
        return;
    }
    default:
        printf("?");
    }
}

// The frame's function's variables (or just `only`), as lldb's "frame variable" writes them.
void print_variables(char const* only)
{
    u64 const linked = program_counter(s_debugger.state) - s_debugger.bias;
    auto const* function = s_debugger.info ? s_debugger.info->function_at(linked) : nullptr;
    if (!function) {
        printf("no debug information for where it's stopped\n");
        return;
    }
    Debug::ExpressionContext context;
    auto const state = s_debugger.state;
    context.read_register = [state](u32 number) { return dwarf_register(state, number); };
    context.read_memory = [](u64 address) { return read_u64(address); };
    context.canonical_frame_address = frame_pointer(state) + 16;
    auto const base = Debug::evaluate_frame_base(function->frame_base.span(), context);
    if (!base.is_error())
        context.frame_base = base.value();
    bool any = false;
    for (auto const& variable : function->variables) {
        if (only && variable.name.view() != StringView(only, strlen(only)))
            continue;
        any = true;
        printf("(%s) %s = ", s_debugger.info->type_name(variable.type).characters(), variable.name.characters());
        auto const where = Debug::evaluate_location(variable.location.span(), context);
        if (where.is_error()) {
            printf("<not available>\n");
            continue;
        }
        switch (where.value().kind) {
        case Debug::LocationKind::Memory:
            print_value(variable.type, where.value().value, 0);
            break;
        case Debug::LocationKind::Register:
            printf("0x%llx", static_cast<unsigned long long>(dwarf_register(state, static_cast<u32>(where.value().value)).value_or(0)));
            break;
        case Debug::LocationKind::Value:
            printf("%lld", static_cast<long long>(where.value().value));
            break;
        }
        printf("\n");
    }
    if (only && !any)
        printf("error: no variable named '%s' in %s\n", only, function->name.characters());
}

void backtrace()
{
    u64 pc = program_counter(s_debugger.state);
    u64 fp = frame_pointer(s_debugger.state);
    for (int index = 0; index < 64; ++index) {
        printf("  frame #%d: ", index);
        // A return address is after the call: the call's line is the one before it.
        print_location(index == 0 ? pc : pc - 1);
        if (!fp)
            break;
        auto const next_fp = read_u64(fp);
        auto const return_address = read_u64(fp + 8);
        if (!next_fp.has_value() || !return_address.has_value() || return_address.value() == 0)
            break;
        pc = return_address.value() & address_bits;
        fp = next_fp.value();
    }
}

// To the next line of this function, over what it calls.
void next_line()
{
    u64 const linked = program_counter(s_debugger.state) - s_debugger.bias;
    auto const* function = s_debugger.info->function_at(linked);
    auto const from = s_debugger.info->location_of(linked);
    if (!function || !from.has_value()) {
        (void)step_instruction();
        return;
    }
    for (int steps = 0; steps < 100000; ++steps) {
        if (!step_instruction())
            return;
        u64 const now = program_counter(s_debugger.state) - s_debugger.bias;
        if (!function->contains(now)) {
            // In something it called: back to where that returns to, at full speed.
#if defined(__aarch64__)
            u64 const back = s_debugger.state.x[30] & address_bits;
#else
            u64 const back = read_u64(s_debugger.state.rsp).value_or(0);
#endif
            if (!function->contains(back - s_debugger.bias))
                return; // It's returned from this function itself.
            add_breakpoint(back, true);
            if (!resume())
                return;
            if (program_counter(s_debugger.state) != back)
                return; // Something else stopped it on the way.
            continue;
        }
        auto const here = s_debugger.info->location_of(now);
        if (here.has_value() && here->line != from->line)
            return;
    }
}

}

int main(int argc, char** argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: vdb PROGRAM [ARGUMENTS...]\n");
        return 64;
    }
    s_debugger.program = argv[1];
    s_debugger.arguments = argv + 1;
    s_debugger.info = load_debug_info(s_debugger.program);
    printf("(vdb) target create \"%s\"%s\n", s_debugger.program, s_debugger.info ? "" : " (no debug information)");

    char line[512];
    for (;;) {
        printf("(vdb) ");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin))
            break;
        line[strcspn(line, "\n")] = 0;
        char* command = strtok(line, " ");
        char* argument = strtok(nullptr, "");
        if (!command)
            continue;
        if (!strcmp(command, "run") || !strcmp(command, "r")) {
            if (start() && resume())
                report_stop();
        } else if (!strcmp(command, "break") || !strcmp(command, "b")) {
            auto const address = argument ? address_for(argument) : Optional<u64> {};
            if (!address.has_value()) {
                printf("error: no code for '%s'\n", argument ? argument : "");
                continue;
            }
            // Set before it's running by the file's addresses; start() moves them to where it's put.
            add_breakpoint(address.value(), false);
            printf("Breakpoint %zu: where = ", s_debugger.breakpoints.size());
            print_location(address.value());
        } else if (!strcmp(command, "continue") || !strcmp(command, "c")) {
            if (s_debugger.pid && resume())
                report_stop();
        } else if (!strcmp(command, "next") || !strcmp(command, "n")) {
            if (s_debugger.pid && s_debugger.info) {
                next_line();
                if (s_debugger.pid)
                    report_stop();
            }
        } else if (!strcmp(command, "bt")) {
            if (s_debugger.pid)
                backtrace();
        } else if (!strcmp(command, "v") || (!strcmp(command, "frame") && argument && !strncmp(argument, "variable", 8))) {
            if (s_debugger.pid)
                print_variables(nullptr);
        } else if (!strcmp(command, "print") || !strcmp(command, "p")) {
            if (s_debugger.pid && argument)
                print_variables(argument);
        } else if (!strcmp(command, "kill")) {
            if (s_debugger.pid) {
                kill(s_debugger.pid, SIGKILL);
                (void)wait_for_it();
            }
        } else if (!strcmp(command, "quit") || !strcmp(command, "q")) {
            break;
        } else {
            printf("error: '%s' is not a command vdb knows\n", command);
        }
        fflush(stdout);
    }
    if (s_debugger.pid) {
        kill(s_debugger.pid, SIGKILL);
        int status = 0;
        (void)waitpid(s_debugger.pid, &status, 0);
    }
    return 0;
}

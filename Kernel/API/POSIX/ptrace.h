/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// ptrace's, with the numbers a Mac has for those it has. A Mac's debuggers look in through the kernel's task ports for the rest, so what
// to do about memory and registers is this system's own.
#define PT_TRACE_ME 0
#define PT_CONTINUE 7
#define PT_KILL 8
#define PT_STEP 9
#define PT_ATTACH 10
#define PT_DETACH 11
#define PT_DENY_ATTACH 31
// The address is a struct vulture_ptrace_io.
#define VULTURE_PT_IO 32
// The address is a struct vulture_thread_state: of the thread that stopped.
#define VULTURE_PT_GETREGS 33
#define VULTURE_PT_SETREGS 34
// The address is a struct vulture_ptrace_images: where the program and its dynamic linker were put (what's added to
// the addresses in their files), for a debugger to find its way from DWARF to the running program.
#define VULTURE_PT_IMAGES 35
// The address is an array of `data` struct vulture_ptrace_region: the traced process's memory, lowest first. Returns how
// many regions there are, which may be more than there was room for.
#define VULTURE_PT_REGIONS 36
// The address is an array of `data` struct vulture_ptrace_thread: each thread's registers as they were when it last
// left user mode (the process is stopped, so all of them have). Returns how many threads there are.
#define VULTURE_PT_THREADS 37

#define VULTURE_PTRACE_READ 1
#define VULTURE_PTRACE_WRITE 2

struct vulture_ptrace_images {
    unsigned long long program_bias;
    unsigned long long linker_bias;
};
#define VULTURE_REGION_SHARED 1 // Others may see what's written: MAP_SHARED.
#define VULTURE_REGION_FILE 2   // From a file.
struct vulture_ptrace_region {
    unsigned long long start;
    unsigned long long end; // Past its last byte.
    int protection;         // PROT_*.
    unsigned int tag;       // What mmap was told it's for: VM_MEMORY_* (<mach/vm_statistics.h>), or 0.
    unsigned int flags;     // VULTURE_REGION_*.
    unsigned int reserved;
};
struct vulture_ptrace_io {
    unsigned long long operation;
    void* target_address; // In the traced program.
    void* local_address;  // In this one.
    unsigned long long length; // In: how much. Out: how much was done.
};

#if defined(__aarch64__)
struct vulture_thread_state {
    unsigned long long x[31];
    unsigned long long sp;
    unsigned long long pc;
    unsigned long long pstate;
};
#else
struct vulture_thread_state {
    unsigned long long r15, r14, r13, r12, r11, r10, r9, r8;
    unsigned long long rdi, rsi, rbp, rdx, rcx, rbx, rax;
    unsigned long long rip;
    unsigned long long rflags;
    unsigned long long rsp;
};
#endif

struct vulture_ptrace_thread {
    int tid;
    int reserved;
    struct vulture_thread_state state;
};

// What's first in a core dump (Meta: an ELF core file), in a note of this type with the name "VULTURE".
#define VULTURE_NOTE_THREAD 1

struct vulture_core_thread {
    int signal;
    int pid;
    char name[32];
    struct vulture_thread_state state;
};

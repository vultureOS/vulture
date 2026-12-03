/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibDebug/DebugInfo.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// vdb, driven as a person would at its prompt, on /usr/tests/debuggee: run until it crashes, and it says the function,
// file and line it crashed on and its variables' values; stop at a breakpoint, look, go on a line, and let it finish.

namespace {

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr, "debugger: line %d: %s\n", __LINE__, #condition);  \
            exit(1);                                                           \
        }                                                                      \
    } while (0)

// What vdb says to these commands, running the debuggee with these arguments.
char* session(char const* commands, char const* argument)
{
    int input[2], output[2];
    CHECK(pipe(input) == 0 && pipe(output) == 0);
    pid_t const child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        dup2(input[0], 0);
        dup2(output[1], 1);
        dup2(output[1], 2);
        close(input[1]);
        close(output[0]);
        alarm(60);
        if (argument)
            execl("/usr/bin/vdb", "vdb", "/usr/tests/debuggee", argument, nullptr);
        else
            execl("/usr/bin/vdb", "vdb", "/usr/tests/debuggee", nullptr);
        _exit(127);
    }
    close(input[0]);
    close(output[1]);
    CHECK(write(input[1], commands, strlen(commands)) == static_cast<ssize_t>(strlen(commands)));
    close(input[1]);
    size_t size = 0, capacity = 4096;
    auto* text = static_cast<char*>(malloc(capacity));
    for (;;) {
        if (size + 1024 > capacity) {
            capacity *= 2;
            text = static_cast<char*>(realloc(text, capacity));
        }
        ssize_t const got = read(output[0], text + size, capacity - size - 1);
        if (got <= 0)
            break;
        size += static_cast<size_t>(got);
    }
    text[size] = 0;
    close(output[0]);
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return text;
}

bool says(char const* text, char const* what)
{
    if (strstr(text, what))
        return true;
    fprintf(stderr, "debugger: vdb didn't say \"%s\"; it said:\n%s\n", what, text);
    return false;
}

// The line the debuggee crashes on, from its DWARF: two below crash_here's own.
unsigned crash_line()
{
    int fd = open("/usr/tests/debuggee.dSYM/Contents/Resources/DWARF/debuggee", O_RDONLY);
    CHECK(fd >= 0);
    struct stat information;
    CHECK(fstat(fd, &information) == 0);
    auto* bytes = static_cast<u8*>(malloc(static_cast<size_t>(information.st_size)));
    CHECK(read(fd, bytes, static_cast<size_t>(information.st_size)) == information.st_size);
    close(fd);
    auto info = Debug::DebugInfo::load({ bytes, static_cast<size_t>(information.st_size) });
    CHECK(!info.is_error());
    auto const* crash = info.value()->function_named("crash_here"_sv);
    CHECK(crash != nullptr);
    return crash->declared.line + 2;
}

}

int main()
{
    // A crash: where, and with what.
    auto* crashed = session("run\nbt\nv\nquit\n", "crash");
    CHECK(says(crashed, "stopped: SIGSEGV"));
    char where[96];
    snprintf(where, sizeof(where), "crash_here at debuggee.cpp:%u", crash_line());
    CHECK(says(crashed, where));
    CHECK(says(crashed, "main at debuggee.cpp:"));
    CHECK(says(crashed, "(int *) nowhere = 0x0"));
    CHECK(says(crashed, "(int) value = 41"));
    printf("debugger: a crash stops at %s, with nowhere = 0x0 and value = 41\n", where);

    // A breakpoint, a line further, and on to the end.
    auto* stepped = session("b add_numbers\nrun\nv\nn\np sum\nc\nquit\n", nullptr);
    CHECK(says(stepped, "Breakpoint 1: where ="));
    CHECK(says(stepped, "stopped: breakpoint"));
    CHECK(says(stepped, "(int) left = 2"));
    CHECK(says(stepped, "(int) right = 3"));
    CHECK(says(stepped, "(int) sum = 5"));
    CHECK(says(stepped, "debuggee: 5 41"));
    CHECK(says(stepped, "exited with status = 0"));
    printf("debugger: a breakpoint in add_numbers shows left = 2 and right = 3, and a line on, sum = 5\n");

    printf("debugger: PASS\n");
    return 0;
}

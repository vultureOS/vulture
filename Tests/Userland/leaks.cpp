/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// `leaks`. /usr/tests/leaker leaks a list of three blocks, a cycle of two, a lone block and a large one, and keeps
// three: leaks finds exactly those it leaked, by pid and by name, and says them as a Mac's would; the process goes on
// afterwards. With MallocStackLogging, each is said under where it was asked for, by function, file and line, and the
// images follow; --nostacks and --nosources leave those out, and -q the header. --atExit runs a program and looks as it
// ends. What it can't look at, and how it was asked, get a Mac's messages and statuses.

namespace {

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            fprintf(stderr, "leaks: line %d: %s\n", __LINE__, #condition); \
            exit(1);                                                       \
        }                                                                  \
    } while (0)

constexpr char const* leaker = "/usr/tests/leaker";
constexpr size_t most_said = 256 * 1024;
constexpr int found_leaks = 1;
constexpr int could_not_look = 255;

struct Leaked {
    unsigned long long list[3] {};
    unsigned long long cycle[2] {};
    unsigned long long lone { 0 };
    unsigned long long large { 0 };
};

char const* run(char const* command, int& status)
{
    static char output[most_said];
    output[0] = '\0';
    FILE* pipe = popen(command, "r");
    CHECK(pipe);
    size_t length = 0;
    size_t got;
    while (length + 1 < sizeof(output) && (got = fread(output + length, 1, sizeof(output) - 1 - length, pipe)) > 0)
        length += got;
    output[length] = '\0';
    int const result = pclose(pipe);
    status = WIFEXITED(result) ? WEXITSTATUS(result) : 128;
    return output;
}

bool contains(char const* text, char const* part)
{
    return strstr(text, part) != nullptr;
}

bool ends_with(char const* text, char const* end)
{
    size_t const length = strlen(text);
    size_t const end_length = strlen(end);
    return length >= end_length && strcmp(text + length - end_length, end) == 0;
}

// What leaker printed.
Leaked read_leaked(char const* said)
{
    Leaked leaked;
    char const* list = strstr(said, "list ");
    char const* cycle = strstr(said, "cycle ");
    char const* lone = strstr(said, "lone ");
    char const* large = strstr(said, "large ");
    CHECK(list && cycle && lone && large);
    CHECK(sscanf(list, "list %llx %llx %llx", &leaked.list[0], &leaked.list[1], &leaked.list[2]) == 3);
    CHECK(sscanf(cycle, "cycle %llx %llx", &leaked.cycle[0], &leaked.cycle[1]) == 2);
    CHECK(sscanf(lone, "lone %llx", &leaked.lone) == 1);
    CHECK(sscanf(large, "large %llx", &leaked.large) == 1);
    return leaked;
}

// The pid in "Process PID: ", the first after `from`.
int pid_in(char const* said)
{
    char const* line = strstr(said, "\nProcess ");
    while (line && (line[9] < '0' || line[9] > '9'))
        line = strstr(line + 1, "\nProcess ");
    CHECK(line);
    return atoi(line + 9);
}

// The counts and the trees, as a Mac's leaks says them without stacks: all in one set, the most bytes first.
void expected_trees(char* out, size_t size, int pid, Leaked const& leaked)
{
    unsigned long long const lower = leaked.cycle[0] < leaked.cycle[1] ? leaked.cycle[0] : leaked.cycle[1];
    unsigned long long const higher = leaked.cycle[0] < leaked.cycle[1] ? leaked.cycle[1] : leaked.cycle[0];
    snprintf(out, size,
        "Process %d: 7 leaks for 21072 total leaked bytes.\n"
        "\n"
        "    7 (20.6K) << TOTAL >>\n"
        "      1 (20.0K) ROOT LEAK: %#llx [20464]\n"
        "      1 (240 bytes) ROOT LEAK: %#llx [240]\n"
        "\n"
        "      2 (224 bytes) ROOT CYCLE: %#llx [112]\n"
        "         1 (112 bytes) ROOT CYCLE: %#llx [112]\n"
        "            CYCLE BACK TO %#llx [112]\n"
        "\n"
        "      3 (144 bytes) ROOT LEAK: %#llx [48]\n"
        "         2 (96 bytes) %#llx [48]\n"
        "            1 (48 bytes) %#llx [48]\n"
        "\n",
        pid, leaked.large, leaked.lone, lower, higher, lower, leaked.list[0], leaked.list[1], leaked.list[2]);
}

void check_header(char const* report, int pid)
{
    char expected[512];
    snprintf(expected, sizeof(expected), "Process:         leaker [%d]\nPath:            /usr/tests/leaker\nLoad Address:    0x", pid);
    if (strncmp(report, expected, strlen(expected)) != 0)
        fprintf(stderr, "leaks: the report:\n%s\n", report);
    CHECK(strncmp(report, expected, strlen(expected)) == 0);
    CHECK(contains(report, "\nIdentifier:      leaker\nVersion:         0\n"));
#if defined(__aarch64__)
    CHECK(contains(report, "\nCode Type:       ARM64\nPlatform:        vultureOS\n"));
#else
    CHECK(contains(report, "\nCode Type:       X86-64\nPlatform:        vultureOS\n"));
#endif
    CHECK(contains(report, "\nTarget Type:     live task\n\nDate/Time:       "));
    CHECK(contains(report, "\nReport Version:  7\nAnalysis Tool:   /usr/bin/leaks\n\nPhysical footprint:         "));
    snprintf(expected, sizeof(expected), "\nIdle exit:                  untracked\n----\n\nleaks Report Version: 4.0\nProcess %d: ", pid);
    CHECK(contains(report, expected));
    snprintf(expected, sizeof(expected), "\nProcess %d: ", pid);
    char const* nodes = strstr(report, expected);
    CHECK(nodes && contains(nodes, " nodes malloced for ") && contains(nodes, " KB\n"));
}

struct Child {
    pid_t pid { -1 };
    int go { -1 };
    FILE* said { nullptr };
};

// leaker, waiting: its input and output are ours.
Child start_leaker()
{
    int input[2];
    int output[2];
    CHECK(pipe(input) == 0 && pipe(output) == 0);
    pid_t const pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        dup2(input[0], STDIN_FILENO);
        dup2(output[1], STDOUT_FILENO);
        close(input[0]);
        close(input[1]);
        close(output[0]);
        close(output[1]);
        char const* arguments[] = { "leaker", "wait", nullptr };
        char const* environment[] = { nullptr };
        execve(leaker, const_cast<char* const*>(arguments), const_cast<char* const*>(environment));
        _exit(127);
    }
    close(input[0]);
    close(output[1]);
    return { pid, input[1], fdopen(output[0], "r") };
}

void finds_what_was_leaked()
{
    auto const child = start_leaker();
    CHECK(child.said);
    static char said[4096];
    size_t length = 0;
    char line[256];
    while (fgets(line, sizeof(line), child.said) && strcmp(line, "ready\n") != 0) {
        size_t const line_length = strlen(line);
        CHECK(length + line_length < sizeof(said));
        memcpy(said + length, line, line_length + 1);
        length += line_length;
    }
    auto const leaked = read_leaked(said);
    static char trees[2048];
    expected_trees(trees, sizeof(trees), child.pid, leaked);

    char command[128];
    snprintf(command, sizeof(command), "/usr/bin/leaks %d", child.pid);
    int status = 0;
    char const* report = run(command, status);
    if (status != found_leaks || !ends_with(report, trees))
        fprintf(stderr, "leaks: leaks said (%d):\n%s\nand not:\n%s\n", status, report, trees);
    CHECK(status == found_leaks);
    check_header(report, child.pid);
    char expected[128];
    snprintf(expected, sizeof(expected), "\nParent Process:  leaks [%d]\n", getpid());
    CHECK(contains(report, expected));
    CHECK(ends_with(report, trees));

    // By name, and quietly: the counts and the trees, and nothing more.
    report = run("/usr/bin/leaks -q leaker", status);
    CHECK(status == found_leaks);
    snprintf(expected, sizeof(expected), "Process %d: ", child.pid);
    CHECK(strncmp(report, expected, strlen(expected)) == 0);
    CHECK(ends_with(report, trees));

    // It was let go: it reads its byte, and ends.
    CHECK(write(child.go, "g", 1) == 1);
    close(child.go);
    fclose(child.said);
    CHECK(waitpid(child.pid, &status, 0) == child.pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("leaks: what was leaked, by pid and by name\n");
}

// The group of trees whose first block was asked for in `function`: its stack, outermost first, ends in malloc.
char const* check_group(char const* report, char const* kind, char const* function, char const* tree)
{
    char heading[256];
    snprintf(heading, sizeof(heading), "STACK OF 1 INSTANCE OF '%s: <malloc in %s>':\n", kind, function);
    char const* group = strstr(report, heading);
    if (!group)
        fprintf(stderr, "leaks: no \"%s\" in:\n%s\n", heading, report);
    CHECK(group);
    char const* frames = group + strlen(heading);
    char const* end = strstr(frames, "====\n");
    CHECK(end);
    size_t const frames_length = static_cast<size_t>(end - frames);
    char text[4096];
    CHECK(frames_length < sizeof(text));
    memcpy(text, frames, frames_length);
    text[frames_length] = '\0';
    char called[128];
    snprintf(called, sizeof(called), " %s + ", function);
    CHECK(contains(text, called));
    CHECK(contains(text, "  leaker.cpp:"));
    CHECK(contains(text, " leak_things + "));
    CHECK(contains(text, "\n0   libSystem.B.dylib"));
    CHECK(contains(text, " malloc + "));
    // Numbered from the outermost, where the thread began, down to 0.
    char const* first_end = strchr(text, '\n');
    CHECK(first_end && strstr(text, " thread_entry + ") && strstr(text, " thread_entry + ") < first_end);
    int const outermost = atoi(text);
    int lines = 0;
    for (char const* c = text; *c; ++c)
        lines += *c == '\n';
    CHECK(outermost + 1 == lines);
    CHECK(strncmp(end + 5, tree, strlen(tree)) == 0);
    return group;
}

void says_where_each_was_asked_for()
{
    setenv("MallocStackLogging", "1", 1);
    int status = 0;
    char const* report = run("/usr/bin/leaks --atExit -- /usr/tests/leaker", status);
    if (status != found_leaks)
        fprintf(stderr, "leaks: leaks --atExit said (%d):\n%s\n", status, report);
    CHECK(status == found_leaks);
    auto const leaked = read_leaked(report);
    char const* header = strstr(report, "Process:         leaker [");
    CHECK(header);
    int const pid = atoi(header + strlen("Process:         leaker ["));
    CHECK(contains(report, "\nleaks Report Version: 4.0, multi-line stacks\n"));
    char expected[512];
    snprintf(expected, sizeof(expected), "\nProcess %d: 7 leaks for 21072 total leaked bytes.\n\nSTACK OF 1 INSTANCE OF 'ROOT LEAK: <malloc in make_large>':\n",
        pid);
    CHECK(contains(report, expected));

    unsigned long long const lower = leaked.cycle[0] < leaked.cycle[1] ? leaked.cycle[0] : leaked.cycle[1];
    unsigned long long const higher = leaked.cycle[0] < leaked.cycle[1] ? leaked.cycle[1] : leaked.cycle[0];
    char tree[512];
    snprintf(tree, sizeof(tree), "    1 (20.0K) ROOT LEAK: <malloc in make_large %#llx> [20464]\n\n", leaked.large);
    char const* large = check_group(report, "ROOT LEAK", "make_large", tree);
    snprintf(tree, sizeof(tree), "    1 (240 bytes) ROOT LEAK: <malloc in make_lone %#llx> [240]\n\n", leaked.lone);
    char const* lone = check_group(report, "ROOT LEAK", "make_lone", tree);
    snprintf(tree, sizeof(tree),
        "    2 (224 bytes) ROOT CYCLE: <malloc in make_cycle %#llx> [112]\n"
        "       1 (112 bytes) ROOT CYCLE: <malloc in make_cycle %#llx> [112]\n"
        "          CYCLE BACK TO <malloc in make_cycle %#llx> [112]\n\n",
        lower, higher, lower);
    char const* cycle = check_group(report, "ROOT CYCLE", "make_cycle", tree);
    snprintf(tree, sizeof(tree),
        "    3 (144 bytes) ROOT LEAK: <malloc in make_list %#llx> [48]\n"
        "       2 (96 bytes) <malloc in make_list %#llx> [48]\n"
        "          1 (48 bytes) <malloc in make_list %#llx> [48]\n"
        "\n\n\nBinary Images:\n",
        leaked.list[0], leaked.list[1], leaked.list[2]);
    char const* list = check_group(report, "ROOT LEAK", "make_list", tree);
    // The most bytes first.
    CHECK(large < lone && lone < cycle && cycle < list);
    CHECK(contains(report, " +leaker (0) /usr/tests/leaker\n"));
    CHECK(contains(report, "  libSystem.B.dylib (0) /usr/lib/libSystem.B.dylib\n"));

    // Without the stacks: as if there were none.
    report = run("/usr/bin/leaks --nostacks --atExit -- /usr/tests/leaker", status);
    CHECK(status == found_leaks);
    auto const plain = read_leaked(report);
    int const plain_pid = pid_in(strstr(report, "leaks Report Version"));
    CHECK(contains(report, "\nleaks Report Version: 4.0\nProcess "));
    static char trees[2048];
    expected_trees(trees, sizeof(trees), plain_pid, plain);
    CHECK(ends_with(report, trees));
    CHECK(!contains(report, "STACK OF") && !contains(report, "Binary Images:"));

    // Without files and lines, or the header and the images. What it runs says it's keeping stacks, as a Mac's does.
    report = run("/usr/bin/leaks -q --nosources --atExit -- /usr/tests/leaker 2>&1", status);
    CHECK(status == found_leaks);
    CHECK(contains(report, "STACK OF 1 INSTANCE OF 'ROOT LEAK: <malloc in make_list>':\n"));
    CHECK(!contains(report, "leaker.cpp:") && !contains(report, "Process:  ") && !contains(report, "Binary Images:"));
    CHECK(contains(report, "leaker(") && contains(report, ") MallocStackLogging: recording malloc stacks using lite mode\n"));
    unsetenv("MallocStackLogging");
    printf("leaks: where each was asked for\n");
}

void finds_nothing_when_nothing_was_leaked()
{
    int status = 0;
    char const* report = run("/usr/bin/leaks --atExit -- /usr/tests/leaker clean", status);
    if (status != 0)
        fprintf(stderr, "leaks: leaks said (%d):\n%s\n", status, report);
    CHECK(status == 0);
    char expected[128];
    snprintf(expected, sizeof(expected), "Process %d: 0 leaks for 0 total leaked bytes.\n\n", pid_in(strstr(report, "leaks Report Version")));
    CHECK(ends_with(report, expected));
    printf("leaks: nothing leaked\n");
}

// "leaks[PID]: " before each line of what's said.
bool says(char const* said, char const* what)
{
    for (char const* line = said; *line;) {
        char const* end = strchr(line, '\n');
        if (!end)
            return false;
        char const* bracket = strstr(line, "]: ");
        if (strncmp(line, "leaks[", 6) == 0 && bracket && bracket < end && strncmp(bracket + 3, what, strlen(what)) == 0)
            return true;
        line = end + 1;
    }
    return false;
}

void says_what_a_mac_would_of_what_it_cannot_do()
{
    int status = 0;
    char const* said = run("/usr/bin/leaks no-such-program-here 2>&1", status);
    CHECK(status == could_not_look);
    CHECK(says(said,
        "leaks cannot find any existing process you have access to which has a name like 'no-such-program-here'; try running with `sudo`.\n"));
    CHECK(says(said, "[fatal] mach port for process 0 not valid\n"));

    said = run("/usr/bin/leaks 999999 2>&1", status);
    CHECK(status == could_not_look);
    CHECK(says(said, "leaks cannot examine process 999999 (with name like '999999') because it no longer appears to be running.\n"));

    said = run("/usr/bin/leaks 1 2>&1", status);
    CHECK(status == could_not_look);
    CHECK(says(said, "leaks cannot examine process 1 ("));
    CHECK(contains(said, ") because you do not have appropriate privileges to examine it; try running with `sudo`.\n"));

    said = run("/usr/bin/leaks --atExit -- /no/such/program 2>&1", status);
    CHECK(status == could_not_look);
    CHECK(says(said, "[fatal] Unable to launch --atExit command '/no/such/program': No such file or directory\n"));

    said = run("/usr/bin/leaks 2>&1", status);
    CHECK(status == could_not_look);
    CHECK(strncmp(said, "[invalid usage]: no process specified\n\nleaks: Search through a process for leaked memory.\n\n"
                        "Usage: leaks [options] pid | partial-process-name\n",
              strlen("[invalid usage]: no process specified\n\nleaks: Search through a process for leaked memory.\n\n"
                     "Usage: leaks [options] pid | partial-process-name\n"))
        == 0);
    CHECK(contains(said, "\n        -q/--quiet             suppress the process description header and footer\n"));

    said = run("/usr/bin/leaks --help 2>&1", status);
    CHECK(status == 0 && strncmp(said, "leaks: Search through a process for leaked memory.\n", 51) == 0);
    printf("leaks: what it cannot do\n");
}

}

int main()
{
    // Its own output, whatever else is said, comes in order.
    setvbuf(stdout, nullptr, _IONBF, 0);
    finds_what_was_leaked();
    says_where_each_was_asked_for();
    finds_nothing_when_nothing_was_leaked();
    says_what_a_mac_would_of_what_it_cannot_do();
    printf("leaks: PASS\n");
    return 0;
}

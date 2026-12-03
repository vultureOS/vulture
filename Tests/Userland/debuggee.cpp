/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <stdio.h>
#include <string.h>

// Something for a debugger, and Tests/Userland/dwarf.cpp, to find their way round: built without optimizing (so every
// variable is where its DWARF says, all the time), stripped as everything installed is, with its DWARF beside it in
// debuggee.dSYM. Run with "crash", it writes to nowhere, in crash_here, on the line marked so.

struct Point {
    int x;
    int y;
};

int add_numbers(int left, int right)
{
    int sum = left + right;
    return sum;
}

Point make_point(int x, int y)
{
    Point point { x, y };
    return point;
}

int distance_squared(Point const* point)
{
    int across = point->x * point->x;
    int down = point->y * point->y;
    return across + down;
}

void crash_here(int* nowhere, int value)
{
    *nowhere = value; // The crash.
}

int main(int argc, char** argv)
{
    int total = add_numbers(2, 3);
    Point point = make_point(total, 4);
    int squared = distance_squared(&point);
    printf("debuggee: %d %d\n", total, squared);
    if (argc > 1 && strcmp(argv[1], "crash") == 0)
        crash_here(nullptr, squared);
    return 0;
}

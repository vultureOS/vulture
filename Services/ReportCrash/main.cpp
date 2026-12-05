/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "CrashWindow.h"
#include "Reporter.h"
#include <LibUI/Application.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// ReportCrash, in each person's session, as a Mac's: each crash of theirs, as the kernel says of it in
// /dev/crashreports, written up in ~/Library/Logs/DiagnosticReports (which Console shows), each frame with its file
// and line where its program has a dSYM; and for an application, a window saying it quit unexpectedly.
//
//     ReportCrash          as the session has it
//     ReportCrash --once   the next crash written up, and where it went, then done: for the tests

namespace {

constexpr char const* crash_reports = "/dev/crashreports";

int write_up_one(int fd)
{
    printf("reportcrash: ready\n");
    fflush(stdout);
    for (;;) {
        auto written = ReportCrash::take_one(fd);
        if (written.is_error()) {
            fprintf(stderr, "ReportCrash: %s\n", strerror(written.error().code()));
            return 1;
        }
        if (written.value().has_value()) {
            printf("reportcrash: wrote %s\n", written.value()->path.characters());
            return 0;
        }
    }
}

// Everything there is to read, each written up, and an application's crash shown.
void write_up_all(int fd)
{
    for (;;) {
        auto written = ReportCrash::take_one(fd);
        if (written.is_error()) {
            fprintf(stderr, "ReportCrash: %s\n", strerror(written.error().code()));
            return;
        }
        if (!written.value().has_value())
            return;
        auto report = written.release_value().release_value();
        printf("reportcrash: wrote %s\n", report.path.characters());
        fflush(stdout);
        // A program with no window of its own says nothing on the screen, as on a Mac.
        if (report.crash.is_application())
            ReportCrash::show_crash_window(move(report));
    }
}

}

int main(int argc, char** argv)
{
    signal(SIGPIPE, SIG_IGN);
    bool const once = argc > 1 && strcmp(argv[1], "--once") == 0;
    int const fd = open(crash_reports, O_RDONLY | O_CLOEXEC | (once ? 0 : O_NONBLOCK));
    if (fd < 0) {
        fprintf(stderr, "ReportCrash: %s: %s\n", crash_reports, strerror(errno));
        return 1;
    }
    if (once)
        return write_up_one(fd);

    auto application_or_error = UI::Application::create();
    if (application_or_error.is_error()) {
        fprintf(stderr, "ReportCrash: cannot reach the window server\n");
        return 1;
    }
    auto application = application_or_error.release_value();
    (void)application->event_loop().watch(fd, Core::EventLoop::Interest::Read, [fd] { write_up_all(fd); });
    printf("reportcrash: ready\n");
    fflush(stdout);
    return application->exec();
}

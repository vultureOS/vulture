/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibUI/Application.h>
#include <LibUI/Controls.h>
#include <LibUI/Layout.h>
#include <signal.h>
#include <stdio.h>

// An application that crashes, for what's shown when one does (Tests/UI/Milestones/m29-crashes.chat): a window, then,
// a moment later, a write through a null pointer.

using namespace UI;

namespace {

// Long enough for its window to be on the screen first.
constexpr u64 crash_after_milliseconds = 500;

[[gnu::noinline]] void crash_now(int volatile* nowhere)
{
    *nowhere = 1;
}

}

int main()
{
    signal(SIGPIPE, SIG_IGN);
    auto application_or_error = Application::create("Crasher"_sv, "com.vulture.test.Crasher"_sv);
    if (application_or_error.is_error()) {
        fprintf(stderr, "Crasher: cannot reach the window server\n");
        return 1;
    }
    auto application = application_or_error.release_value();
    application->set_main_menu(application->standard_menus());
    auto& window = application->make_window<UI::Window>("Crasher"_sv, Gfx::IntRect { 0, 0, 320, 160 }, WS::WindowTitled);
    window.center_on_screen();
    auto& stack = window.set_content<StackView>(Axis::Vertical, 8, Alignment::Center, Insets::all(40));
    (void)stack.add<Label>("About to crash."_sv, Appearance::the().named_font("headline"_sv));
    window.show();
    (void)application->event_loop().add_timer(crash_after_milliseconds, false, [] { crash_now(nullptr); });
    printf("crasher: ready\n");
    fflush(stdout);
    return application->exec();
}

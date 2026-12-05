/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "CrashWindow.h"
#include <Desktop.h>
#include <LibUI/Application.h>
#include <LibUI/Controls.h>
#include <LibUI/Window.h>
#include <stdio.h>
#include <string.h>

// The window's measures are Metrics' crashReporter, estimated (Tests/UI/Measured/sources.json) until the VM has a
// Mac's to measure.

namespace ReportCrash {

namespace {

using namespace UI;
using namespace Gfx;

Appearance const& tokens()
{
    return Appearance::the();
}

float metric(StringView name)
{
    StringBuilder key;
    key.appendff("crashReporter.{}", name);
    return tokens().metric(key.view());
}

class ApplicationIcon final : public View {
public:
    explicit ApplicationIcon(String icon)
        : m_icon(move(icon))
    {
    }

    [[nodiscard]] FloatSize intrinsic_size() const override
    {
        float const size = metric("iconSize"_sv);
        return { size, size };
    }

    void draw(Graphics& graphics) override
    {
        int const scale = static_cast<int>(graphics.scale());
        auto bitmap = Desktop::icon_named(m_icon.is_empty() ? "GenericApplication"_sv : m_icon.view(), static_cast<int>(width()), scale);
        if (bitmap)
            graphics.painter().draw_bitmap(*bitmap, FloatRect { 0, 0, width(), height() });
    }

private:
    String m_icon;
};

// What each button does, by its index.
enum Choice : size_t {
    Ignore = 0,
    Report = 1,
    Reopen = 2,
};

void act_on(size_t choice, Written const&);

// Everything in its place: the icon on the left, the words beside it, the buttons under them on the right.
class CrashContent final : public View {
public:
    CrashContent(Written written, Function<void()> close)
        : m_written(move(written))
        , m_close(move(close))
    {
        auto const& t = tokens();
        m_icon = &add<ApplicationIcon>(MUST(String::from_view(m_written.icon.view())));
        StringBuilder message;
        message.appendff("{} quit unexpectedly.", m_written.application_name.is_empty() ? m_written.crash.process.view() : m_written.application_name.view());
        m_message = &add<Label>(message.view(), t.named_font("headline"_sv));
        m_message->set_wraps(true);
        m_information = &add<Label>("Click Reopen to open the application again. Click Report to see more details and send a report to Apple."_sv, t.named_font("small"_sv));
        m_information->set_wraps(true);
        // In the order a Mac has them, the default last; what each means is its index.
        StringView const titles[] = { "Ignore"_sv, "Report\xE2\x80\xA6"_sv, "Reopen"_sv };
        for (size_t i = 0; i < array_size(titles); ++i) {
            auto& button = add<Button>(titles[i], i == 2 ? ButtonStyle::Default : ButtonStyle::Push);
            button.on_action = [this, i] { choose(i); };
            m_buttons.append(&button);
        }
    }

    // Once: a button and then Return before the window's gone is still one choice.
    void choose(size_t choice)
    {
        if (m_chosen)
            return;
        m_chosen = true;
        act_on(choice, m_written);
        m_close();
    }

    // How tall it is, `width` wide.
    float height_for(float width)
    {
        float const text_width = width - metric("textLeft"_sv) - metric("textRight"_sv);
        float const message_height = height_of(*m_message, text_width);
        float const information_height = height_of(*m_information, text_width);
        float const text_bottom = metric("textTop"_sv) + message_height + metric("textGap"_sv) + information_height;
        float const icon_bottom = metric("iconTop"_sv) + metric("iconSize"_sv);
        float const button_height = m_buttons[0]->intrinsic_size().height;
        return max(text_bottom, icon_bottom) + metric("buttonsTop"_sv) + button_height + metric("buttonsBottom"_sv);
    }

    void layout() override
    {
        float const icon_size = metric("iconSize"_sv);
        m_icon->set_frame({ metric("iconLeft"_sv), metric("iconTop"_sv), icon_size, icon_size });
        float const text_left = metric("textLeft"_sv);
        float const text_width = width() - text_left - metric("textRight"_sv);
        float const message_height = height_of(*m_message, text_width);
        m_message->set_frame({ text_left, metric("textTop"_sv), text_width, message_height });
        float const information_top = metric("textTop"_sv) + message_height + metric("textGap"_sv);
        m_information->set_frame({ text_left, information_top, text_width, height_of(*m_information, text_width) });
        float right = width() - metric("textRight"_sv);
        float const button_height = m_buttons[0]->intrinsic_size().height;
        float const top = height() - metric("buttonsBottom"_sv) - button_height;
        for (size_t i = m_buttons.size(); i-- > 0;) {
            float const button_width = max(m_buttons[i]->intrinsic_size().width, metric("buttonMinimum"_sv));
            right -= button_width;
            m_buttons[i]->set_frame({ right, top, button_width, button_height });
            right -= metric("buttonGap"_sv);
        }
    }

private:
    static float height_of(Label& label, float width)
    {
        label.set_frame({ 0, 0, width, Appearance::line_height(label.font()) });
        return label.intrinsic_size().height;
    }

    Written m_written;
    Function<void()> m_close;
    bool m_chosen { false };
    ApplicationIcon* m_icon { nullptr };
    Label* m_message { nullptr };
    Label* m_information { nullptr };
    Vector<Button*> m_buttons;
};

// The applications whose window is up: one that crashes again before it's answered gets no second window, as one
// that crashes as it starts would otherwise pile them up.
Vector<String> s_showing;

bool is_showing(StringView bundle)
{
    for (auto const& shown : s_showing) {
        if (shown.view() == bundle)
            return true;
    }
    return false;
}

void stop_showing(StringView bundle)
{
    for (size_t i = 0; i < s_showing.size(); ++i) {
        if (s_showing[i].view() == bundle) {
            s_showing.remove(i);
            return;
        }
    }
}

void act_on(size_t choice, Written const& written)
{
    if (choice == Report) {
        // In Console, which opens a report as a Mac's does.
        if (auto opened = Desktop::open_path(written.path.view()); opened.is_error())
            fprintf(stderr, "ReportCrash: can't show %s: %s\n", written.path.characters(), strerror(opened.error().code()));
        return;
    }
    if (choice == Reopen) {
        auto bundle = Desktop::read_bundle(written.bundle_path.view());
        if (bundle.is_error() || Desktop::open_application(bundle.value()).is_error())
            fprintf(stderr, "ReportCrash: can't reopen %s\n", written.bundle_path.characters());
    }
}

}

void show_crash_window(Written written)
{
    if (is_showing(written.bundle_path.view())) {
        printf("reportcrash: %s's window is up already\n", written.crash.process.characters());
        fflush(stdout);
        return;
    }
    s_showing.append(MUST(String::from_view(written.bundle_path.view())));
    float const width = metric("width"_sv);
    auto process = MUST(String::from_view(written.crash.process.view()));
    // Made at a nominal size, then measured, then put where it goes. No title bar: an alert's.
    auto* window = new UI::Window(StringView {}, { 0, 0, static_cast<int>(width), 100 }, 0);
    auto close = [window, bundle = MUST(String::from_view(written.bundle_path.view()))] {
        stop_showing(bundle.view());
        window->hide();
        Platform::the().defer([window] { delete window; });
    };
    auto& content = window->set_content<CrashContent>(move(written), move(close));
    int const height = static_cast<int>(content.height_for(width));
    auto const screen = Platform::the().screen_size();
    // A third of the way down, as an alert over nothing goes.
    window->set_frame({ (screen.width - static_cast<int>(width)) / 2, (screen.height - height) / 3, static_cast<int>(width), height });
    window->set_default_action([&content] { content.choose(Reopen); });
    window->set_cancel_action([&content] { content.choose(Ignore); });
    window->show();
    window->backend().activate();
    printf("reportcrash: shown %s\n", process.characters());
    fflush(stdout);
}

}

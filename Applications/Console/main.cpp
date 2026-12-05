/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "LogLine.h"
#include "ReportsPane.h"
#include <ConfigurationEndpoint.h>
#include <Desktop.h>
#include <LibIPC/Bootstrap.h>
#include <LibIPC/Listener.h>
#include <LibUI/Application.h>
#include <LibUI/Containers.h>
#include <LibUI/TableView.h>
#include <LibUI/TextField.h>
#include <LogEndpoint.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

// The unified log, as it happens: what logd has, then every new entry as it arrives. And the reports in
// ~/Library/Logs and /Library/Logs, as a Mac's Console has them in its sidebar: a crash's translated, as it shows one.
//
//     Console [REPORT...]   those reports shown

using namespace UI;
using namespace Gfx;

namespace {

Appearance const& tokens()
{
    return Appearance::the();
}

bool contains_ignoring_case(StringView text, StringView part)
{
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    if (part.length() > text.length())
        return false;
    for (size_t i = 0; i + part.length() <= text.length(); ++i) {
        size_t j = 0;
        while (j < part.length() && lower(text[i + j]) == lower(part[j]))
            ++j;
        if (j == part.length())
            return true;
    }
    return false;
}

class LogModel final : public TableModel {
public:
    [[nodiscard]] size_t row_count() const override { return m_shown.size(); }

    [[nodiscard]] String text_at(size_t row, size_t column) const override
    {
        Console::LogLine line;
        auto const& text = m_lines[m_shown[row]];
        if (!Console::parse_log_line(text.view(), line))
            return column == 3 ? MUST(String::from_view(text.view())) : String {};
        switch (column) {
        case 0:
            return MUST(String::from_view(line.time));
        case 1:
            return MUST(String::from_view(line.type));
        case 2:
            return MUST(String::from_view(line.process));
        case 3:
            return MUST(String::from_view(line.message));
        default:
            return {};
        }
    }

    // False if it is filtered out, or the header `log` prints.
    bool add(StringView line)
    {
        // The oldest go, past the limit.
        size_t limit = static_cast<size_t>(tokens().metric("console.limit"_sv));
        if (m_lines.size() >= limit) {
            m_lines.remove(0);
            rebuild();
        }
        m_lines.append(MUST(String::from_view(line)));
        if (matches(line)) {
            m_shown.append(m_lines.size() - 1);
            return true;
        }
        return false;
    }

    void clear()
    {
        m_lines.clear();
        m_shown.clear();
    }

    void set_filter(StringView text)
    {
        m_filter = MUST(String::from_view(text));
        rebuild();
    }

    [[nodiscard]] size_t total() const { return m_lines.size(); }

private:
    [[nodiscard]] bool matches(StringView line) const
    {
        return m_filter.is_empty() || contains_ignoring_case(line, m_filter.view());
    }

    void rebuild()
    {
        m_shown.clear();
        for (size_t i = 0; i < m_lines.size(); ++i) {
            if (matches(m_lines[i].view()))
                m_shown.append(i);
        }
    }

    Vector<String> m_lines;
    Vector<size_t> m_shown;
    String m_filter;
};

class ConsoleApplication;

class Stream final : public LogStreamStub {
public:
    explicit Stream(ConsoleApplication& owner)
        : m_owner(owner)
    {
    }

    void entry(IPC::Sender const&, String line) override;

private:
    ConsoleApplication& m_owner;
};

// The right of the window, behind the log and the reports: the sidebar's material shows through the rest.
class ConsoleContent final : public View {
public:
    void draw(Graphics& graphics) override
    {
        auto const sidebar = tokens().metric("console.sidebarWidth"_sv);
        graphics.fill({ sidebar, 0, width() - sidebar, height() }, tokens().color("windowBackground"_sv));
    }

    void layout() override
    {
        for (auto const& child : children())
            child->set_frame({ 0, 0, width(), height() });
    }
};

// What the Mac's called, as its sidebar says.
String computer_name()
{
    auto port = IPC::look_up("com.vulture.SystemConfiguration.configd"_sv);
    if (!port.is_error()) {
        ConfigurationProxy configd(port.release_value());
        auto answer = configd.get("ComputerName"_sv);
        if (!answer.is_error() && answer.value().found)
            return move(answer.value().value);
    }
    return MUST(String::from_view("vultureOS"_sv));
}

class ConsoleApplication {
public:
    ConsoleApplication()
        : m_stream(*this)
    {
        auto const& t = tokens();
        int width = static_cast<int>(t.metric("console.width"_sv));
        int height = static_cast<int>(t.metric("console.height"_sv));
        auto& window = Application::the().make_window<UI::Window>("Console"_sv, IntRect { 0, 0, width, height }, WS::WindowTitled | WS::WindowResizable | WS::WindowUnifiedTitle);
        window.center_on_screen();
        window.set_transparent(true);
        float const sidebar_width = t.metric("console.sidebarWidth"_sv);
        window.set_sidebar_material(sidebar_width);
        window.set_sheet_top(t.metric("window.toolbarUnified"_sv));
        auto& root = window.set_content<ConsoleContent>();
        auto& split = root.add<SplitView>();
        build_sidebar(split.add_pane<Sidebar>(sidebar_width, sidebar_width));

        auto& right = split.add_pane<StackView>(0, t.metric("console.contentMinimum"_sv), Axis::Vertical);
        build_toolbar(right.add<Toolbar>());
        build_log(right);
        m_reports = &right.add<Console::ReportsPane>();
        m_reports->set_stretch(1, 1);
        m_reports->set_hidden(true);

        auto& status_row = right.add<StackView>(Axis::Horizontal, 8, Alignment::Center, Insets { 0, 12, 0, 12 });
        status_row.set_fixed_height(t.metric("console.statusHeight"_sv));
        m_status = &status_row.add<Label>(StringView {});
        m_status->set_style(LabelStyle::Secondary);
        m_status->set_stretch(1, 0);

        m_window = &window;
        window.show();
        m_sidebar->select_row(m_device_row);
        connect(0);
    }

    // Each report, in its kind's list: the last of them shown.
    void open_reports(Span<StringView const> paths)
    {
        for (auto const path : paths) {
            if (path.starts_with('-'))
                continue;
            auto const kind = Console::kind_of(path);
            // Its kind's row first: choosing that shows the kind's list afresh, and nothing in it chosen yet.
            if (kind.has_value())
                m_sidebar->select_row(m_report_rows[static_cast<size_t>(kind.value())]);
            if (!kind.has_value() || !m_reports->show_file(path)) {
                fprintf(stderr, "Console: %.*s isn't a report\n", static_cast<int>(path.length()), path.characters_without_null_termination());
                continue;
            }
            show_pane(true);
            printf("console: showing %.*s\n", static_cast<int>(path.length()), path.characters_without_null_termination());
            fflush(stdout);
        }
    }

    void line_arrived(StringView line)
    {
        bool shown = m_model.add(line);
        // Following along, unless a row is being looked at.
        changed(shown && m_table->selected_row() < 0);
    }

private:
    void build_sidebar(Sidebar& sidebar)
    {
        m_sidebar = &sidebar;
        sidebar.set_top_padding(tokens().metric("window.toolbarCompact"_sv));
        sidebar.add_section("Devices"_sv);
        m_device_row = sidebar.add_row(computer_name().view(), Symbol::Display);
        sidebar.add_section("Reports"_sv);
        for (size_t i = 0; i < Console::report_kind_count; ++i)
            m_report_rows[i] = sidebar.add_row(Console::report_kind_title(static_cast<Console::ReportKind>(i)), Symbol::File);
        sidebar.on_select = [this](size_t row) { chose_row(row); };
    }

    void build_toolbar(Toolbar& toolbar)
    {
        auto const& t = tokens();
        toolbar.set_left_padding(t.metric("toolbar.paddingRight"_sv));
        m_title = &toolbar.add_item<Label>("Console"_sv, t.named_font("headline"_sv));
        m_levels = &toolbar.add_segmented();
        m_levels->add_segment("Default"_sv);
        m_levels->add_segment("Info"_sv);
        m_levels->add_segment("Debug"_sv);
        m_levels->set_selected(0);
        m_levels->on_change = [this](size_t level) { connect(static_cast<u8>(level)); };
        (void)toolbar.add_button(Symbol::ClearCircle, [this] {
            m_model.clear();
            changed(false);
        },
            "Clear"_sv);
        (void)toolbar.add_button(Symbol::Refresh, [this] { reload(); }, "Reload"_sv);
        toolbar.add_flexible_space();
        auto& search = toolbar.add_search(t.metric("console.searchWidth"_sv));
        search.on_change = [this, &search] {
            m_model.set_filter(search.text());
            m_reports->set_filter(search.text());
            changed(false);
        };
    }

    void build_log(StackView& right)
    {
        auto& table = right.add<TableView>(&m_model);
        m_table = &table;
        table.set_stretch(1, 1);
        table.set_alternating_rows(true);
        table.add_column("Time"_sv, 140);
        table.add_column("Type"_sv, 76);
        table.add_column("Process"_sv, 130);
        table.add_column("Message"_sv, 534);
    }

    void chose_row(size_t row)
    {
        if (row == m_device_row) {
            show_pane(false);
            return;
        }
        for (size_t i = 0; i < Console::report_kind_count; ++i) {
            if (m_report_rows[i] != row)
                continue;
            m_reports->show_kind(static_cast<Console::ReportKind>(i));
            show_pane(true);
            return;
        }
    }

    // The reports, or the Mac's log.
    void show_pane(bool reports)
    {
        m_table->set_hidden(reports);
        m_reports->set_hidden(!reports);
        m_title->set_text(reports ? Console::report_kind_title(m_reports->kind()) : "Console"_sv);
        (void)m_window->make_first_responder(reports ? &m_reports->table() : m_table);
        update_status();
    }

    void reload()
    {
        if (!m_reports->is_hidden()) {
            m_reports->reload();
            update_status();
            return;
        }
        connect(static_cast<u8>(max(m_levels->selected_index(), 0)));
    }

    void connect(u8 level)
    {
        m_listener = nullptr;
        m_model.clear();
        auto port = IPC::look_up("com.vulture.logd"_sv);
        if (port.is_error()) {
            m_table->reload();
            m_status->set_text("The log service cannot be reached."_sv);
            return;
        }
        LogProxy logd(port.release_value());
        auto earlier = logd.show(0, level, 0, StringView {});
        if (!earlier.is_error()) {
            auto const& lines = earlier.value().lines;
            for (size_t i = 0; i < lines.size(); ++i)
                (void)m_model.add(lines[i].view());
        }
        auto sink = IPC::create_port();
        if (!sink.is_error()) {
            auto accepted = logd.stream(move(sink.value().send), level, 0, StringView {});
            if (!accepted.is_error() && accepted.value()) {
                m_listener = adopt_own(*new IPC::Listener(Application::the().event_loop(), move(sink.value().receive), [this](IPC::ReceivedMessage& message) {
                    (void)m_stream.handle(message);
                }));
            }
        }
        changed(true);
    }

    void changed(bool follow)
    {
        m_table->reload();
        if (follow && m_model.row_count() > 0)
            m_table->scroll_to_row(m_model.row_count() - 1);
        update_status();
    }

    void update_status()
    {
        StringBuilder status;
        if (m_reports->is_hidden())
            status.appendff("{} of {} messages", m_model.row_count(), m_model.total());
        else
            status.appendff("{} of {} reports", m_reports->shown_count(), m_reports->total());
        m_status->set_text(status.view());
    }

    LogModel m_model;
    Stream m_stream;
    UI::Window* m_window { nullptr };
    Sidebar* m_sidebar { nullptr };
    size_t m_device_row { 0 };
    size_t m_report_rows[Console::report_kind_count] {};
    Label* m_title { nullptr };
    SegmentedControl* m_levels { nullptr };
    TableView* m_table { nullptr };
    Console::ReportsPane* m_reports { nullptr };
    Label* m_status { nullptr };
    OwnPtr<IPC::Listener> m_listener;
};

void Stream::entry(IPC::Sender const&, String line)
{
    m_owner.line_arrived(line.view());
}

}

int main(int argc, char** argv)
{
    signal(SIGPIPE, SIG_IGN);
    auto application_or_error = Application::create("Console"_sv, "com.vulture.Console"_sv);
    if (application_or_error.is_error()) {
        fprintf(stderr, "Console: cannot reach the window server\n");
        return 1;
    }
    auto application = application_or_error.release_value();
    application->set_main_menu(application->standard_menus());
    ConsoleApplication console;
    Vector<StringView> reports;
    for (int i = 1; i < argc; ++i)
        reports.append(StringView(argv[i], strlen(argv[i])));
    console.open_reports(reports.span());
    application->on_open_arguments = [&console](Span<StringView const> arguments) { console.open_reports(arguments); };
    printf("console: ready\n");
    fflush(stdout);
    return application->exec();
}

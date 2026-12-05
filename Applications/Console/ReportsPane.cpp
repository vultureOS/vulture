/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "ReportsPane.h"
#include <Desktop.h>
#include <LibLocale/Locale.h>
#include <LibUI/ScrollView.h>
#include <string.h>
#include <time.h>

namespace Console {

namespace {

using namespace UI;

Appearance const& tokens()
{
    return Appearance::the();
}

// As the person's region writes a date and time.
Locale::LocaleData const& region()
{
    Desktop::Preferences preferences("com.vulture.desktop"_sv);
    auto const* found = Locale::find_locale(preferences.string("region"_sv).value_or("en_US"_sv));
    return found ? *found : Locale::default_locale();
}

String date_of(i64 seconds)
{
    time_t const moment = static_cast<time_t>(seconds);
    tm parts {};
    i32 offset = 0;
    if (localtime_r(&moment, &parts))
        offset = static_cast<i32>(parts.tm_gmtoff);
    return MUST(Locale::format_date(region(), seconds, Locale::Style::Medium, Locale::Style::Medium, offset));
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

}

String ReportModel::text_at(size_t row, size_t column) const
{
    auto const& report = this->report(row);
    switch (column) {
    case 0:
        return MUST(String::from_view(report.process.view()));
    case 1:
        return date_of(report.modified);
    case 2:
        return MUST(String::from_view(report.type.view()));
    default:
        return {};
    }
}

void ReportModel::set_reports(Vector<ReportFile> reports)
{
    m_reports = move(reports);
    rebuild();
}

void ReportModel::add_first(ReportFile report)
{
    Vector<ReportFile> reports;
    reports.append(move(report));
    for (auto& existing : m_reports)
        reports.append(move(existing));
    set_reports(move(reports));
}

void ReportModel::set_filter(StringView filter)
{
    m_filter = MUST(String::from_view(filter));
    rebuild();
}

Optional<size_t> ReportModel::row_of(StringView path) const
{
    for (size_t row = 0; row < m_shown.size(); ++row) {
        if (m_reports[m_shown[row]].path.view() == path)
            return row;
    }
    return {};
}

void ReportModel::rebuild()
{
    m_shown.clear();
    for (size_t i = 0; i < m_reports.size(); ++i) {
        if (m_filter.is_empty() || contains_ignoring_case(m_reports[i].process.view(), m_filter.view()))
            m_shown.append(i);
    }
}

ReportsPane::ReportsPane()
    : SplitView(Axis::Vertical)
{
    auto const& t = tokens();
    auto& table = add_pane<TableView>(t.metric("console.reportListHeight"_sv), t.metric("console.reportListMinimum"_sv), &m_model);
    m_table = &table;
    table.set_alternating_rows(true);
    table.add_column("Process"_sv, t.metric("console.processColumn"_sv));
    table.add_column("Date Last Modified"_sv, t.metric("console.dateColumn"_sv));
    table.add_column("Type"_sv, t.metric("console.typeColumn"_sv));
    table.on_selection_change = [this] { show_selected(); };

    auto& scroll = add_pane<ScrollView>(0, t.metric("console.reportListMinimum"_sv));
    auto& text = scroll.make_document<TextView>();
    m_text = &text;
    text.set_editable(false);
    text.set_wraps(false);
    text.set_font({ t.metric("console.reportFontSize"_sv), FontWeight::Regular, true });
    text.set_text_inset(t.metric("console.reportInset"_sv));
}

void ReportsPane::show_kind(ReportKind kind)
{
    m_kind = kind;
    m_shown_path = {};
    m_model.set_reports(list_reports(kind));
    m_table->clear_selection();
    m_table->reload();
    m_text->set_text(StringView {});
}

bool ReportsPane::show_file(StringView path)
{
    auto described = describe_report(path);
    if (!described.has_value())
        return false;
    show_kind(described->kind);
    m_model.set_filter(StringView {});
    // One from elsewhere (Downloads, say) is shown too: first, as the one asked for.
    if (!m_model.row_of(path).has_value())
        m_model.add_first(move(described->file));
    m_table->reload();
    auto const row = m_model.row_of(path);
    if (!row.has_value())
        return false;
    m_table->select_row(row.value());
    m_table->scroll_to_row(row.value());
    show_selected();
    return true;
}

void ReportsPane::set_filter(StringView filter)
{
    m_model.set_filter(filter);
    m_table->clear_selection();
    m_table->reload();
    m_text->set_text(StringView {});
}

void ReportsPane::reload()
{
    auto const chosen = move(m_shown_path);
    show_kind(m_kind);
    if (auto const row = m_model.row_of(chosen.view()); row.has_value()) {
        m_table->select_row(row.value());
        show_selected();
    }
}

void ReportsPane::show_selected()
{
    int const row = m_table->selected_row();
    if (row < 0) {
        m_shown_path = {};
        m_text->set_text(StringView {});
        return;
    }
    auto const& report = m_model.report(static_cast<size_t>(row));
    if (report.path.view() == m_shown_path.view())
        return;
    m_shown_path = MUST(String::from_view(report.path.view()));
    auto text = report_text(report.path.view());
    if (text.is_error()) {
        StringBuilder message;
        message.appendff("The report can't be read: {}", StringView(strerror(text.error().code())));
        m_text->set_text(message.view());
        return;
    }
    m_text->set_text(text.value().view());
}

}

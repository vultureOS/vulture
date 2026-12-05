/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "Reports.h"
#include <LibUI/Containers.h>
#include <LibUI/TableView.h>
#include <LibUI/TextView.h>

namespace Console {

class ReportModel final : public UI::TableModel {
public:
    [[nodiscard]] size_t row_count() const override { return m_shown.size(); }
    [[nodiscard]] String text_at(size_t row, size_t column) const override;

    void set_reports(Vector<ReportFile>);
    // At the top, ahead of the rest.
    void add_first(ReportFile);
    void set_filter(StringView);
    [[nodiscard]] ReportFile const& report(size_t row) const { return m_reports[m_shown[row]]; }
    // The row it's in, if it's shown.
    [[nodiscard]] Optional<size_t> row_of(StringView path) const;
    [[nodiscard]] size_t total() const { return m_reports.size(); }

private:
    void rebuild();

    Vector<ReportFile> m_reports;
    Vector<size_t> m_shown;
    String m_filter;
};

// A kind of report: the list of them, and under it the one chosen, as Console shows it.
class ReportsPane final : public UI::SplitView {
public:
    ReportsPane();

    void show_kind(ReportKind);
    // That report, in its kind's list; false if it isn't one.
    bool show_file(StringView path);
    void set_filter(StringView);
    // Read again, keeping what's chosen.
    void reload();

    [[nodiscard]] ReportKind kind() const { return m_kind; }
    [[nodiscard]] UI::TableView& table() { return *m_table; }
    [[nodiscard]] size_t shown_count() const { return m_model.row_count(); }
    [[nodiscard]] size_t total() const { return m_model.total(); }

private:
    void show_selected();

    ReportModel m_model;
    ReportKind m_kind { ReportKind::Crash };
    UI::TableView* m_table { nullptr };
    UI::TextView* m_text { nullptr };
    String m_shown_path;
};

}

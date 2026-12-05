/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <LibBase/Error.h>
#include <LibBase/Optional.h>
#include <LibBase/String.h>
#include <LibBase/Vector.h>

namespace Console {

// The Reports in Console's sidebar, in its order.
enum class ReportKind : u8 {
    Crash,
    Spin,
    Log,
    Diagnostic,
    Analytics,
};

constexpr size_t report_kind_count = 5;

[[nodiscard]] StringView report_kind_title(ReportKind);

struct ReportFile {
    String path;
    String process;
    // Seconds since 1970.
    i64 modified { 0 };
    // Its extension, as the list's Type says.
    String type;
};

struct DescribedReport {
    ReportFile file;
    ReportKind kind;
};

// The report at `path`, wherever it is, as it's listed; none if it isn't a file of a kind Console shows.
Optional<DescribedReport> describe_report(StringView path);

// The reports of a kind, this person's and the system's, the newest first.
[[nodiscard]] Vector<ReportFile> list_reports(ReportKind);

// Which kind a report is, by its name, and an .ips by what its header says it is.
[[nodiscard]] Optional<ReportKind> kind_of(StringView path);

// As Console shows it: a crash translated, as a Mac's is, then the whole of it; anything else, as it is.
[[nodiscard]] ErrorOr<String> report_text(StringView path);

}

#
# Copyright (c) 2022-2026, Krisna Pranav
#
# SPDX-License-Identifier: GPL-3.0-or-later
#

# Each crash, written up: a report in ~/Library/Logs/DiagnosticReports, and for an application, a window saying so.
vulture_add_program(ReportCrash SOURCES main.cpp Reporter.cpp CrashWindow.cpp DESTINATION System/Library/CoreServices LIBRARIES LibDesktop LibDebug)

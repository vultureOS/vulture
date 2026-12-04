#
# Copyright (c) 2022-2026, Krisna Pranav
#
# SPDX-License-Identifier: GPL-3.0-or-later
#

# What a program's DWARF says of it: functions, lines, types and where variables are; and crash reports.
add_library(LibDebug STATIC
    CrashReport.cpp
    CrashReportFormat.cpp
    CrashReportShared.cpp
    CrashReportTranslation.cpp
    DebugInfo.cpp
    Expression.cpp
    LineProgram.cpp)

target_link_libraries(LibDebug PUBLIC LibELF LibJSON LibBase)

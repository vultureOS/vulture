#
# Copyright (c) 2022-2026, Krisna Pranav
#
# SPDX-License-Identifier: GPL-3.0-or-later
#

# What a program's DWARF says of it: functions, lines, types and where variables are; crash reports; profiles, with
# what `sample` writes of them; and what `leaks` finds in a process's memory.
add_library(LibDebug STATIC
    CrashReport.cpp
    CrashReportFormat.cpp
    CrashReportShared.cpp
    CrashReportTranslation.cpp
    DebugInfo.cpp
    Identity.cpp
    Expression.cpp
    Leaks.cpp
    LeaksFormat.cpp
    LineProgram.cpp
    Profile.cpp
    ProfileAnalysis.cpp
    SampleReport.cpp)

target_link_libraries(LibDebug PUBLIC LibELF LibJSON LibBase)

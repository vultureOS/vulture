#
# Copyright (c) 2022-2026, Krisna Pranav
#
# SPDX-License-Identifier: GPL-3.0-or-later
#

add_executable(TestLibDebug TestDebug.cpp)
target_link_libraries(TestLibDebug PRIVATE LibTest LibDebug LibBase)
add_test(NAME LibDebug COMMAND TestLibDebug)

add_executable(TestCrashReport TestCrashReport.cpp)
target_link_libraries(TestCrashReport PRIVATE LibTest LibDebug LibBase)
add_test(NAME CrashReport COMMAND TestCrashReport)

add_executable(TestSampleReport TestSampleReport.cpp)
target_link_libraries(TestSampleReport PRIVATE LibTest LibDebug LibBase)
add_test(NAME SampleReport COMMAND TestSampleReport)

add_executable(TestLeaks TestLeaks.cpp)
target_link_libraries(TestLeaks PRIVATE LibTest LibDebug LibBase)
add_test(NAME Leaks COMMAND TestLeaks)

add_executable(TestProfileAnalysis TestProfileAnalysis.cpp)
target_link_libraries(TestProfileAnalysis PRIVATE LibTest LibDebug LibBase)
add_test(NAME ProfileAnalysis COMMAND TestProfileAnalysis)

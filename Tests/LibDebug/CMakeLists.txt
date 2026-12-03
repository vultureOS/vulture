#
# Copyright (c) 2022-2026, Krisna Pranav
#
# SPDX-License-Identifier: GPL-3.0-or-later
#

add_executable(TestLibDebug TestDebug.cpp)
target_link_libraries(TestLibDebug PRIVATE LibTest LibDebug LibBase)
add_test(NAME LibDebug COMMAND TestLibDebug)

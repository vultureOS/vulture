#
# Copyright (c) 2022-2026, Krisna Pranav
#
# SPDX-License-Identifier: GPL-3.0-or-later
#

# Before any test that's a script asks for it (LibDatabase's oracle among them): looked for later, a build directory made
# from nothing has none the first time it's configured.
find_program(VULTURE_PYTHON python3)

add_subdirectory(Kernel)
add_subdirectory(LibAnimation)
add_subdirectory(LibGesture)
add_subdirectory(LibArchive)
add_subdirectory(LibAudio)
add_subdirectory(LibBase)
add_subdirectory(LibACPI)
add_subdirectory(LibCompress)
add_subdirectory(LibCrypto)
add_subdirectory(LibDeviceTree)
add_subdirectory(LibELF)
add_subdirectory(LibDebug)
add_subdirectory(LibGfx)
add_subdirectory(LibHTTP)
add_subdirectory(LibImage)
add_subdirectory(LibDatabase)
add_subdirectory(LibJSON)
add_subdirectory(LibLocale)
add_subdirectory(LibPackage)
add_subdirectory(LibText)
add_subdirectory(LibTLS)
add_subdirectory(LibUI)
add_subdirectory(LibUnicode)
add_subdirectory(LibVT)
add_subdirectory(Applications)
add_subdirectory(LibForeignFS)
add_subdirectory(LibVultureFS)
add_subdirectory(Tools)
add_subdirectory(WindowServer)

# The Parity Ledger's rules: Meta/parity.py.
if(VULTURE_PYTHON)
    add_test(NAME Parity COMMAND ${VULTURE_PYTHON} -I ${VULTURE_SOURCE_ROOT}/Tests/Parity/test_parity.py)
    # Where each of the look's tokens came from, and that what was measured still is (M28).
    add_test(NAME TokenSources COMMAND ${VULTURE_PYTHON} -I ${VULTURE_SOURCE_ROOT}/Meta/token-sources.py)
    # Every command the system installs has a manual page (M29).
    add_test(NAME ManPages COMMAND ${VULTURE_PYTHON} -I ${VULTURE_SOURCE_ROOT}/Meta/make-man-pages.py --check)
endif()

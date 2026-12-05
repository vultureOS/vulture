#
# Copyright (c) 2022-2026, Krisna Pranav
#
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Helpers for the userland part.

# vulture_add_program(<name> SOURCES <files...> [DESTINATION <dir>] [LIBRARIES <libs...>] [STATIC])
#
# A program, installed into the root filesystem at <dir> (without one,
# only under the names given to vulture_install_alias). It is position
# independent (loaded at 0x400000 for now), linked with
# /usr/lib/libSystem.B.dylib, which /usr/lib/dyld loads; STATIC links the
# C library into it instead (an ET_EXEC at 0x400000). Each segment gets
# pages of its own, so code is read-execute and data read-write without
# overlap. The installed copy has no debug information (the one in the
# build tree keeps it, for debuggers); symbols stay, for crash backtraces.
function(vulture_add_program name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "STATIC" "DESTINATION" "SOURCES;LIBRARIES")
    add_executable(${name} ${arg_SOURCES} $<TARGET_OBJECTS:crt0>)
    target_link_options(${name} PRIVATE
        -Wl,-z,max-page-size=4096
        -Wl,-z,separate-loadable-segments
        -Wl,--build-id=none)
    if(arg_STATIC)
        target_link_libraries(${name} PRIVATE ${arg_LIBRARIES} LibCxxRT LibC LibBase LibBaseFreestanding)
        target_link_options(${name} PRIVATE -static -Wl,--image-base=0x400000)
    else()
        target_link_libraries(${name} PRIVATE ${arg_LIBRARIES} System)
        target_link_options(${name} PRIVATE
            -Wl,-Bdynamic
            -Wl,-pie
            -Wl,--dynamic-linker=/usr/lib/dyld
            -Wl,--hash-style=sysv
            -Wl,-z,now
            -Wl,-z,relro)
    endif()
    # Named as the program is (OUTPUT_NAME may differ from the target's name).
    set(installed ${CMAKE_CURRENT_BINARY_DIR}/installed/$<TARGET_FILE_NAME:${name}>)
    add_custom_command(TARGET ${name} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/installed
        COMMAND ${CMAKE_OBJCOPY} --strip-debug $<TARGET_FILE:${name}> ${installed}
        VERBATIM)
    set_target_properties(${name} PROPERTIES VULTURE_INSTALLED_FILE ${installed})
    if(arg_DESTINATION)
        install(PROGRAMS ${installed} DESTINATION ${arg_DESTINATION})
    endif()
endfunction()

# vulture_add_debug_symbols(<program> <directory>)
#
# The program's DWARF, which what's installed has none of, beside it in <directory> as a Mac keeps it:
# NAME.dSYM/Contents/Resources/DWARF/NAME, for a debugger and crash reports to read.
function(vulture_add_debug_symbols program directory)
    set(bundle ${CMAKE_CURRENT_BINARY_DIR}/installed/$<TARGET_FILE_NAME:${program}>.dSYM)
    add_custom_command(TARGET ${program} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${bundle}/Contents/Resources/DWARF
        COMMAND ${CMAKE_OBJCOPY} --only-keep-debug $<TARGET_FILE:${program}> ${bundle}/Contents/Resources/DWARF/$<TARGET_FILE_NAME:${program}>
        VERBATIM)
    install(DIRECTORY ${bundle} DESTINATION ${directory})
endfunction()

# vulture_install_alias(<program> <directory> <name>)
#
# Installs <program> a second time, as <directory>/<name>, for programs
# that act by the name they are run as (egrep, whoami, "[").
function(vulture_install_alias program directory alias)
    get_target_property(installed ${program} VULTURE_INSTALLED_FILE)
    install(PROGRAMS ${installed} DESTINATION ${directory} RENAME ${alias})
endfunction()

# vulture_compile_ipc(<target> <file.ipc>...)
#
# Runs ipcc (built by the host part) on each endpoint description, making
# <file>Endpoint.h in the target's build directory, which its sources (and
# those of what links it) can include as <file>Endpoint.h.
function(vulture_compile_ipc target)
    foreach(source IN LISTS ARGN)
        get_filename_component(stem ${source} NAME_WE)
        get_filename_component(input ${source} ABSOLUTE)
        set(output ${CMAKE_CURRENT_BINARY_DIR}/${stem}Endpoint.h)
        add_custom_command(
            OUTPUT ${output}
            COMMAND ${VULTURE_HOST_TOOLS}/ipcc/ipcc ${input} ${output}
            DEPENDS ${input} ${VULTURE_HOST_TOOLS}/ipcc/ipcc
            COMMENT "ipcc ${source}"
            VERBATIM)
        target_sources(${target} PRIVATE ${output})
    endforeach()
    target_include_directories(${target} PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
endfunction()

# A plugin for Quick View: <name>.qvplugin in <dir>, loaded with dlopen() by QuickViewHelper.
function(vulture_add_quickview_plugin name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "DESTINATION" "SOURCES;LIBRARIES")
    set(target quickview-${name})
    add_library(${target} SHARED ${arg_SOURCES})
    set_target_properties(${target} PROPERTIES PREFIX "" OUTPUT_NAME ${name} SUFFIX ".qvplugin")
    target_include_directories(${target} PRIVATE ${VULTURE_SOURCE_ROOT}/Services/QuickView)
    target_link_libraries(${target} PRIVATE ${arg_LIBRARIES} System)
    target_link_options(${target} PRIVATE
        --ld-path=${VULTURE_LLD_ROOT}/bin/ld.lld
        -nostdlib
        -Wl,-Bdynamic
        -Wl,-shared
        -Wl,-soname,${name}.qvplugin
        -Wl,--hash-style=sysv
        -Wl,-z,now
        -Wl,-z,relro
        -Wl,-z,max-page-size=4096
        -Wl,-z,separate-loadable-segments
        -Wl,--build-id=none)
    set(installed ${CMAKE_CURRENT_BINARY_DIR}/installed/${name}.qvplugin)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/installed
        COMMAND ${CMAKE_OBJCOPY} --strip-debug $<TARGET_FILE:${target}> ${installed}
        VERBATIM)
    install(PROGRAMS ${installed} DESTINATION ${arg_DESTINATION})
endfunction()

# vulture_add_application(<target> SOURCES <files...> NAME <name> IDENTIFIER <id> ICON <icon>
#                         [KIND <what it is>] [DESTINATION <dir>] [EXTENSIONS <extensions...>]
#                         [SANDBOX <a profile in /System/Library/Sandbox/Profiles>]
#                         [LIBRARIES <libs...>])
#
# An application bundle: <dir>/<name>.app, with Contents/MacOS/<target> and an Info.plist
# saying what LibDesktop needs to know. Under Applications here, which is /System/Applications on the system, unless told otherwise.
function(vulture_add_application target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "NAME;IDENTIFIER;ICON;KIND;CATEGORY;DESTINATION;SANDBOX" "SOURCES;LIBRARIES;EXTENSIONS;SERVICES")
    if(NOT arg_DESTINATION)
        set(arg_DESTINATION Applications)
    endif()
    vulture_add_program(${target} SOURCES ${arg_SOURCES} DESTINATION "${arg_DESTINATION}/${arg_NAME}.app/Contents/MacOS" LIBRARIES ${arg_LIBRARIES})
    set(extensions "")
    foreach(extension IN LISTS arg_EXTENSIONS)
        if(extensions)
            string(APPEND extensions ", ")
        endif()
        string(APPEND extensions "\"${extension}\"")
    endforeach()
    # What kind of application, in the words Launcher names a new folder by: public.app-category.utilities, and so on.
    set(category "")
    if(arg_CATEGORY)
        set(category "public.app-category.${arg_CATEGORY}")
    endif()
    # What it can do with someone's text: each is its title and its message, by a bar.
    set(services "")
    foreach(service IN LISTS arg_SERVICES)
        string(REPLACE "|" ";" parts "${service}")
        list(GET parts 0 service_title)
        list(GET parts 1 service_message)
        if(services)
            string(APPEND services ", ")
        endif()
        string(APPEND services "{ \"NSMenuItem\" : \"${service_title}\", \"NSMessage\" : \"${service_message}\" }")
    endforeach()
    set(plist "${CMAKE_CURRENT_BINARY_DIR}/${target}-Info.plist")
    file(WRITE "${plist}" "{\n    \"CFBundleName\" : \"${arg_NAME}\",\n    \"CFBundleIdentifier\" : \"${arg_IDENTIFIER}\",\n    \"CFBundleExecutable\" : \"${target}\",\n    \"CFBundleShortVersionString\" : \"${VULTURE_VERSION}\",\n    \"CFBundleVersion\" : \"${VULTURE_VERSION}\",\n    \"CFBundleIconFile\" : \"${arg_ICON}\",\n    \"VultureKind\" : \"${arg_KIND}\",\n    \"LSApplicationCategoryType\" : \"${category}\",\n    \"VultureSandbox\" : \"${arg_SANDBOX}\",\n    \"CFBundleDocumentExtensions\" : [ ${extensions} ],\n    \"NSServices\" : [ ${services} ]\n}\n")
    install(FILES "${plist}" DESTINATION "${arg_DESTINATION}/${arg_NAME}.app/Contents" RENAME Info.plist)
endfunction()

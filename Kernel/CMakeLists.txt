#
# Copyright (c) 2022-2026, Krisna Pranav
#
# SPDX-License-Identifier: GPL-3.0-or-later
#

set(linker_script ${CMAKE_CURRENT_SOURCE_DIR}/Arch/${CMAKE_SYSTEM_PROCESSOR}/linker.ld)

if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    set(arch_sources
        Arch/x86_64/APIC.cpp
        Arch/x86_64/Boot.S
        Arch/x86_64/CPU.cpp
        Arch/x86_64/Entry.S
        Arch/x86_64/Exceptions.cpp
        Arch/x86_64/PageTable.cpp
        Arch/x86_64/Power.cpp
        Arch/x86_64/SMP.cpp
        Arch/x86_64/ThreadContext.cpp
        Arch/x86_64/UserAccess.S
        Arch/x86_64/UserContext.cpp
        Devices/Input/PS2.cpp
        Devices/Serial/UART16550.cpp
        Firmware/ACPI.cpp)
else()
    set(arch_sources
        Arch/aarch64/Boot.S
        Arch/aarch64/CPU.cpp
        Arch/aarch64/ContextSwitch.S
        Arch/aarch64/Exceptions.cpp
        Arch/aarch64/GIC.cpp
        Arch/aarch64/GICv2.cpp
        Arch/aarch64/GICv3.cpp
        Arch/aarch64/GenericTimer.cpp
        Arch/aarch64/PSCI.cpp
        Arch/aarch64/PageTable.cpp
        Arch/aarch64/SMP.cpp
        Arch/aarch64/ThreadContext.cpp
        Arch/aarch64/UserAccess.S
        Arch/aarch64/UserContext.cpp
        Arch/aarch64/Vectors.S
        Devices/Storage/SDCard.cpp
        Devices/Serial/PL011.cpp)
endif()

add_executable(Kernel
    ${arch_sources}
    BootArguments.cpp
    Bus/PCI/PCI.cpp
    Console/BootScreen.cpp
    Console/Font.cpp
    Console/Framebuffer.cpp
    Console/TextConsole.cpp
    Debug/CrashReports.cpp
    Debug/Profiles.cpp
    Debug/DiskLog.cpp
    Debug/KernelLog.cpp
    Debug/Panic.cpp
    Debug/Symbols.cpp
    Devices/Audio/IntelHDA.cpp
    Devices/Audio/VirtIOSound.cpp
    Devices/Net/E1000.cpp
    Devices/Net/VirtIONet.cpp
    Net/NetworkStack.cpp
    Net/LocalSocket.cpp
    Net/Socket.cpp
    Net/TCP.cpp
    Debug/Sanitizers.cpp
    Security/CodeSigning.cpp
    Security/DebugFault.cpp
    Security/Privacy.cpp
    Security/Sandbox.cpp
    Security/Seal.cpp
    Security/StackProtector.cpp
    Syscalls/SocketCalls.cpp
    Devices/Graphics/FirmwareDisplay.cpp
    Devices/Graphics/VirtIOGPU.cpp
    Devices/Input/Input.cpp
    Devices/Input/VirtIOInput.cpp
    Devices/Storage/AHCIDevice.cpp
    Devices/Storage/BlockDevice.cpp
    Devices/Storage/NVMeDevice.cpp
    Devices/Storage/DiskEvents.cpp
    Devices/Storage/Storage.cpp
    Devices/Storage/VirtIOBlockDevice.cpp
    Devices/USB/HID.cpp
    Devices/USB/MassStorage.cpp
    Devices/USB/XHCI.cpp
    Devices/VirtIO/VirtIO.cpp
    FileSystem/DataVolume.cpp
    FileSystem/DevFS.cpp
    FileSystem/ForeignFS.cpp
    FileSystem/FileDescription.cpp
    FileSystem/FSEvents.cpp
    FileSystem/IOBuffer.cpp
    FileSystem/Inode.cpp
    FileSystem/KQueue.cpp
    FileSystem/Pipe.cpp
    IPC/Port.cpp
    FileSystem/Poll.cpp
    FileSystem/TmpFS.cpp
    FileSystem/VirtualFileSystem.cpp
    FileSystem/VultureFS.cpp
    Init.cpp
    Interrupts/InterruptHandlers.cpp
    Library/CxxRuntime.cpp
    Locking/Mutex.cpp
    Locking/SpinLock.cpp
    Locking/WaitQueue.cpp
    Memory/AddressSpace.cpp
    Memory/AnonymousVMObject.cpp
    Memory/BuddyAllocator.cpp
    Memory/Compressor.cpp
    Memory/Heap.cpp
    Memory/MemoryManager.cpp
    Memory/PhysicalMemory.cpp
    Memory/UserAccess.cpp
    Security/Credentials.cpp
    Security/Random.cpp
    Syscalls/DebugCalls.cpp
    Syscalls/Dispatch.cpp
    Syscalls/EventCalls.cpp
    Syscalls/FileCalls.cpp
    Syscalls/IdentityCalls.cpp
    Syscalls/MemoryCalls.cpp
    Syscalls/PortCalls.cpp
    Syscalls/ProcessCalls.cpp
    Syscalls/SignalCalls.cpp
    Syscalls/SystemCalls.cpp
    Syscalls/ThreadCalls.cpp
    Syscalls/TimeCalls.cpp
    Syscalls/VolumeCalls.cpp
    Tasks/CrashReport.cpp
    Tasks/Process.cpp
    Tasks/ProcessProfile.cpp
    Tasks/Processor.cpp
    Tasks/Scheduler.cpp
    Tasks/Thread.cpp
    Tests/KernelTest.cpp
    Tests/TestBenchmarks.cpp
    Tests/TestHeap.cpp
    Tests/TestLocks.cpp
    Tests/TestMemoryManager.cpp
    Tests/TestPhysicalMemory.cpp
    Tests/TestProcessors.cpp
    Tests/TestScheduler.cpp
    Tests/TestSpinLock.cpp
    Tests/TestThreads.cpp
    Tests/TestTimer.cpp
    Tests/VectorRegisters.S
    Time/Time.cpp
    Time/TimerQueue.cpp
    TTY/Terminals.cpp
    TTY/TTY.cpp)

set_target_properties(Kernel PROPERTIES
    OUTPUT_NAME vulture
    SUFFIX ""
    LINK_DEPENDS ${linker_script})

# What a machine without a clock of its own believes the time is, at first. (From when this was last configured:
# near enough, and it doesn't make every build rebuild this.)
string(TIMESTAMP vulture_build_time "%s" UTC)
set_source_files_properties(Time/Time.cpp PROPERTIES COMPILE_DEFINITIONS "VULTURE_BUILD_TIME=${vulture_build_time}")

# What the sanitizers' own checks call, and what they rest on, can't be checked by them.
if(VULTURE_KERNEL_SANITIZERS)
    set_source_files_properties(
        Debug/Sanitizers.cpp
        Memory/Heap.cpp
        Memory/PhysicalMemory.cpp
        Memory/BuddyAllocator.cpp
        PROPERTIES COMPILE_OPTIONS "-fno-sanitize=kernel-address,undefined")
endif()

target_link_options(Kernel PRIVATE
    -T ${linker_script}
    -Wl,-pie
    -Wl,--no-dynamic-linker
    -Wl,-Bsymbolic
    -Wl,-z,notext
    -Wl,--hash-style=sysv
    -Wl,-z,max-page-size=4096
    -Wl,--build-id=none)

target_link_libraries(Kernel PRIVATE LibACPI LibCompress LibCrypto LibDeviceTree LibELF LibForeignFS LibVultureFS LibUnicode LibBase LibBaseFreestanding)

# The key the system's seal is checked with: see Tools/vseal, and Security/Seal.h.
set(VULTURE_SIGNING_DIR ${VULTURE_HOST_TOOLS}/../../signing CACHE PATH "Where the key that signs the system is")
set(system_key_header ${CMAKE_CURRENT_BINARY_DIR}/generated/SystemKey.h)
add_custom_command(OUTPUT ${system_key_header}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/generated
    COMMAND ${VULTURE_HOST_TOOLS}/vseal/vseal key ${VULTURE_SIGNING_DIR} ${system_key_header}
    DEPENDS ${VULTURE_HOST_TOOLS}/vseal/vseal
    VERBATIM)
add_custom_target(SystemKeyHeader DEPENDS ${system_key_header})
add_dependencies(Kernel SystemKeyHeader)
target_include_directories(Kernel PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)

install(TARGETS Kernel RUNTIME DESTINATION System/Library/Kernels)

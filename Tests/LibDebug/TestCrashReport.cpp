/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/signal_numbers.h>
#include <LibDebug/CrashReport.h>
#include <LibTest/TestCase.h>

// A crash report, from what the kernel says to what Console shows: read, written as an .ips file as a Mac writes one,
// read back from that, and translated, in a Mac's words and columns. /usr/tests/crashreport has the kernel say it of
// a real crash.

namespace {

// As the kernel says it of /usr/tests/debuggee, crashing in crash_here, called from main, on an ARM processor.
constexpr StringView kernel_report = "process 42 debuggee\n"
                                     "parent 7\n"
                                     "user 501\n"
                                     "path /usr/tests/debuggee\n"
                                     "signal 11\n"
                                     "code 1\n"
                                     "exception Data abort (write) at 0x0000000000000000: translation fault, level 0\n"
                                     "address 0x0\n"
                                     "state 0x0 0x1 0x2 0x3 0x4 0x5 0x6 0x7 0x8 0x9 0xa 0xb 0xc 0xd 0xe 0xf 0x10 0x11 0x12 0x13 0x14 "
                                     "0x15 0x16 0x17 0x18 0x19 0x1a 0x1b 0x1c 0xfffff000 0x40001050 0xffffeff0 0x40001034 0x60000000\n"
                                     "extra far 0x0\n"
                                     "extra esr 0x92000046\n"
                                     "frame 0x40001034 0 0x1034 0x14 crash_here\n"
                                     "frame 0x40001050 0 0x1050 0x20 main\n"
                                     "frame 0x7000011c 1 0x11c 0x1c _dyld_start\n"
                                     "frame 0x1234 - 0x0 0x0 ??\n"
                                     "image 0 0x40000000 0x0 0x2000 /usr/tests/debuggee\n"
                                     "image 1 0x70000000 0x0 0x8000 /usr/lib/dyld\n"
                                     "a-newer-key that's passed over\n"_sv;

Debug::Crash reported()
{
    auto crash = Debug::parse_kernel_report(kernel_report);
    VERIFY(!crash.is_error());
    auto value = crash.release_value();
    // What ReportCrash adds.
    value.parent_process = MUST(String::from_view("vsh"_sv));
    value.identifier = MUST(String::from_view("debuggee"_sv));
    value.os_train = MUST(String::from_view("vultureOS 1.0"_sv));
    value.os_build = MUST(String::from_view("1A0"_sv));
    // 2026-12-05 12:01:02.3456, an hour east of Greenwich.
    value.time = 1796472062 - 3600;
    value.ten_thousandths = 3456;
    value.utc_offset_minutes = 60;
    value.uptime_seconds = 1000;
    value.incident = MUST(String::from_view("0A1B2C3D-0000-4000-8000-000000000001"_sv));
    value.cpu_type = MUST(String::from_view("ARM-64"_sv));
    // As a dSYM would say.
    value.frames[0].source_file = MUST(String::from_view("debuggee.cpp"_sv));
    value.frames[0].source_line = 40;
    return value;
}

bool contains(StringView text, StringView part)
{
    return text.find(part).has_value();
}

}

TEST_CASE(the_kernels_report_is_read)
{
    auto const crash = reported();
    EXPECT_EQ(crash.pid, 42);
    EXPECT(crash.process.view() == "debuggee"_sv);
    EXPECT_EQ(crash.parent_pid, 7);
    EXPECT_EQ(crash.uid, 501u);
    EXPECT(crash.path.view() == "/usr/tests/debuggee"_sv);
    EXPECT_EQ(crash.signal, SIGSEGV);
    EXPECT(crash.address.has_value() && crash.address.value() == 0);
    EXPECT_EQ(crash.state.size(), 34u);
    EXPECT_EQ(crash.frames.size(), 4u);
    EXPECT(crash.frames[0].symbol.view() == "crash_here"_sv);
    EXPECT_EQ(crash.frames[0].symbol_offset, 0x14u);
    EXPECT(crash.frames[2].image.has_value() && crash.frames[2].image.value() == 1);
    EXPECT(!crash.frames[3].image.has_value());
    EXPECT(crash.frames[3].symbol.is_empty());
    EXPECT_EQ(crash.images.size(), 2u);
    EXPECT(crash.images[1].name.view() == "dyld"_sv);
    EXPECT(!crash.is_application());
}

TEST_CASE(a_report_that_isnt_one_is_refused)
{
    EXPECT(Debug::parse_kernel_report("nothing to see\n"_sv).is_error());
    EXPECT(Debug::parse_kernel_report("process 1 x\nframe 0x10 5 0x10 0x0 f\n"_sv).is_error());
    EXPECT(Debug::parse_kernel_report("process 1 x\nparent zero\n"_sv).is_error());
}

TEST_CASE(it_is_written_as_a_mac_writes_an_ips_file)
{
    auto const crash = reported();
    auto const ips = MUST(Debug::to_ips(crash));
    auto const text = ips.view();
    // A line saying what it is, then the report, each member on a line of its own.
    EXPECT(text.starts_with("{\"app_name\":\"debuggee\",\"timestamp\":\"2026-12-05 12:01:02.34 +0100\""_sv));
    EXPECT(contains(text, "\"bug_type\":\"309\""_sv));
    EXPECT(contains(text, "\n{\n  \"uptime\" : 1000,\n  \"procRole\" : \"Unspecified\""_sv));
    EXPECT(contains(text, "\n  \"osVersion\" : {\n    \"train\" : \"vultureOS 1.0\",\n    \"build\" : \"1A0\",\n    \"releaseType\" : \"User\"\n  },"_sv));
    EXPECT(contains(text, "\"captureTime\" : \"2026-12-05 12:01:02.3456 +0100\""_sv));
    // Slashes as a Mac writes them.
    EXPECT(contains(text, "\"procPath\" : \"\\/usr\\/tests\\/debuggee\""_sv));
    EXPECT(contains(text, "\"exception\" : {\"codes\":\"0x0000000000000001, 0x0000000000000000\",\"rawCodes\":[1,0],\"type\":\"EXC_BAD_ACCESS\",\"signal\":\"SIGSEGV\",\"subtype\":\"KERN_INVALID_ADDRESS at 0x0000000000000000\"}"_sv));
    EXPECT(contains(text, "\"termination\" : {\"flags\":0,\"code\":11,\"namespace\":\"SIGNAL\",\"indicator\":\"Segmentation fault: 11\",\"byProc\":\"exc handler\",\"byPid\":42}"_sv));
    EXPECT(contains(text, "{\"imageOffset\":4148,\"symbol\":\"crash_here\",\"symbolLocation\":20,\"imageIndex\":0,\"sourceLine\":40,\"sourceFile\":\"debuggee.cpp\"}"_sv));
    EXPECT(contains(text, "\"esr\":{\"value\":2449473606,\"description\":\"(Data Abort) byte write Translation fault\"}"_sv));
    EXPECT(text.ends_with("}\n"_sv));
    auto const name = MUST(Debug::report_file_name(crash));
    EXPECT(name.view() == "debuggee-2026-12-05-120102.ips"_sv);
}

TEST_CASE(an_ips_file_is_read_back)
{
    auto const crash = reported();
    auto const ips = MUST(Debug::to_ips(crash));
    auto const read = MUST(Debug::from_ips(ips.view()));
    EXPECT_EQ(read.pid, 42);
    EXPECT(read.process.view() == "debuggee"_sv);
    EXPECT(read.path.view() == "/usr/tests/debuggee"_sv);
    EXPECT_EQ(read.signal, SIGSEGV);
    EXPECT_EQ(read.time, crash.time);
    EXPECT_EQ(read.ten_thousandths, 3456u);
    EXPECT_EQ(read.utc_offset_minutes, 60);
    EXPECT_EQ(read.frames.size(), 4u);
    EXPECT_EQ(read.frames[0].address, 0x40001034u);
    EXPECT_EQ(read.frames[0].source_line, 40u);
    EXPECT(read.frames[2].symbol.view() == "_dyld_start"_sv);
    EXPECT_EQ(read.state.size(), 34u);
    EXPECT_EQ(read.state[32], 0x40001034u);
    // The same, written again.
    auto const again = MUST(Debug::to_ips(read));
    EXPECT(again.view() == ips.view());
    EXPECT(Debug::from_ips("{\"bug_type\":\"288\"}\n{}"_sv).is_error());
}

TEST_CASE(it_is_translated_as_console_shows_it)
{
    auto const crash = reported();
    auto const ips = MUST(Debug::to_ips(crash));
    auto const translated = MUST(Debug::translate(crash, ips.view()));
    auto const text = translated.view();
    EXPECT(text.starts_with("-------------------------------------\nTranslated Report (Full Report Below)\n-------------------------------------\n\n"_sv));
    EXPECT(contains(text, "\nProcess:               debuggee [42]\nPath:                  /usr/tests/debuggee\nIdentifier:            debuggee\nVersion:               ???\nCode Type:             ARM-64 (Native)\nParent Process:        vsh [7]\nUser ID:               501\n\n"_sv));
    EXPECT(contains(text, "Date/Time:             2026-12-05 12:01:02.3456 +0100\nOS Version:            vultureOS 1.0 (1A0)\nReport Version:        12\n"_sv));
    EXPECT(contains(text, "Exception Type:        EXC_BAD_ACCESS (SIGSEGV)\nException Codes:       KERN_INVALID_ADDRESS at 0x0000000000000000\nException Codes:       0x0000000000000001, 0x0000000000000000\n"_sv));
    EXPECT(contains(text, "Termination Reason:    Namespace SIGNAL, Code 11 Segmentation fault: 11\n"_sv));
    EXPECT(contains(text, "\nThread 0 Crashed:\n0   debuggee                      \t        0x40001034 crash_here + 20 (debuggee.cpp:40)\n"
                          "1   debuggee                      \t        0x40001050 main + 32\n"
                          "2   dyld                          \t        0x7000011c _dyld_start + 28\n"
                          "3   ???                           \t            0x1234 ???\n"_sv));
    EXPECT(contains(text, "Thread 0 crashed with ARM Thread State (64-bit):\n    x0: 0x0000000000000000   x1: 0x0000000000000001   x2: 0x0000000000000002   x3: 0x0000000000000003\n"_sv));
    EXPECT(contains(text, "\n    x8: 0x0000000000000008   x9: 0x0000000000000009  x10: 0x000000000000000a  x11: 0x000000000000000b\n"_sv));
    EXPECT(contains(text, "\n   x28: 0x000000000000001c   fp: 0x00000000fffff000   lr: 0x0000000040001050\n    sp: 0x00000000ffffeff0   pc: 0x0000000040001034 cpsr: 0x60000000\n   far: 0x0000000000000000  esr: 0x92000046 (Data Abort) byte write Translation fault\n"_sv));
    EXPECT(contains(text, "\nBinary Images:\n        0x40000000 -         0x40001fff debuggee (*) /usr/tests/debuggee\n        0x70000000 -         0x70007fff dyld (*) /usr/lib/dyld\n"_sv));
    EXPECT(contains(text, "\n-----------\nFull Report\n-----------\n\n{\"app_name\""_sv));
}

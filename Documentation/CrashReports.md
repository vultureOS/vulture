# Crash reports

When a program crashes, the kernel says what it knows, ReportCrash writes it up as a Mac would, and Console shows it.

```
  crash ──► kernel ──► /dev/crashreports ──► ReportCrash ──► ~/Library/Logs/DiagnosticReports/NAME-DATE.ips ──► Console
            (what it                         (when, which      (a Mac's .ips: a header line, then the body)          (translated,
             knows)                           version, lines)                                                         as a Mac's)
                                                   │
                                                   └──► "NAME quit unexpectedly." (an application's only)
```

## The kernel: `/dev/crashreports`

A process killed by a signal whose default is to dump core (SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE, SIGABRT, SIGSYS
and the like), from a fault or sent to itself (`abort()`) but not by `kill` from elsewhere, is described by
`Process::report_crash` (`Kernel/Tasks/CrashReport.cpp`): the backtrace goes to the kernel's log, as it always has, and
a report to `Kernel/Debug/CrashReports.cpp`, which keeps the last 16.

Each open of `/dev/crashreports` reads from the next crash on, a report a read, each whole (EMSGSIZE if the buffer is too
small for it: 8192 bytes always is). A person reads only their own crashes, by effective uid; root reads everyone's.
A read waits for one, unless the file's non-blocking, and `poll` says it's readable only when there's one of the
reader's own. One person's crashes take at most half of the 16: past that, a new one of theirs pushes out their own
oldest, so crashing over and over can't push out anyone else's before they're read.

A report is lines of `key value`:

| Key | Value |
|---|---|
| `process` | pid and name |
| `parent` | the parent's pid |
| `user` | the effective uid |
| `path` | the program's path, as it was run |
| `signal`, `code` | the signal and its `si_code` (Linux's numbers: SIGBUS is 7) |
| `exception` | the kernel's own account of it: `Data abort (write) at 0x0: translation fault, level 1` |
| `address` | where the fault was, for SIGSEGV and SIGBUS, null too |
| `state` | the thread's registers, in hex, in `vulture_thread_state`'s order |
| `extra` | the processor's own: `far` and `esr` on AArch64, `cr2`, `trap` and `error` on x86-64 |
| `frame` | `ADDRESS IMAGE ADDRESS-IN-FILE OFFSET SYMBOL`, from the top (`-` for no image) |
| `image` | `INDEX BIAS LOWEST HIGHEST PATH`: 0 is the program, 1 its dynamic linker, then its libraries |

Anything else is ignored, so a newer kernel can say more. What a program chose (its name, its path, its libraries'
names and their symbols) has any control character written as `?`, so none of it can start a line of its own. Libraries
are read for their symbols up to 16 MiB of them in all; past that a frame is `??`.

## LibDebug: from that to a Mac's

`Libraries/LibDebug/CrashReport.h`, made in `CrashReport.cpp` (the kernel's, and source lines), `CrashReportFormat.cpp`
(the `.ips` file), `CrashReportTranslation.cpp` (what Console shows) and `CrashReportShared.cpp` (what the last two both
say: times, exception codes, what the processor said):

- `parse_kernel_report` reads the kernel's. An image's path is kept only if it's absolute with no `.` or `..` in it
  (a library by its own name is in `/usr/lib/`); any other is named but not read.
- `add_source_locations` finds each frame's function and file and line in the image's DWARF, from its `.dSYM`
  (`PATH.dSYM/Contents/Resources/DWARF/NAME`) or the image itself. A return address is looked up a byte before, as it's
  the call's line that's wanted.
- `to_ips` writes an `.ips` file as macOS 15 does: bug type 309, a header line of JSON, then the body, each of its
  members on a line of its own; `from_ips` reads one back (`to_ips(from_ips(x)) == x`).
- `translate` is what Console shows: the report as people read it (`Exception Type:  EXC_BAD_ACCESS (SIGSEGV)`, the
  crashed thread's frames, its registers, `Binary Images:`), then the whole of it, in a Mac's columns.

The exception type follows from the signal (SIGSEGV and SIGBUS are EXC_BAD_ACCESS, SIGILL EXC_BAD_INSTRUCTION, SIGTRAP
EXC_BREAKPOINT, SIGFPE EXC_ARITHMETIC, the rest EXC_CRASH), its codes from `si_code` and the address
(KERN_INVALID_ADDRESS for a page that isn't there, KERN_PROTECTION_FAILURE for one that's there but not for that).

## ReportCrash

`/System/Library/CoreServices/ReportCrash`, in each person's session (LoginWindow starts it), reads
`/dev/crashreports` and for each crash adds what the kernel doesn't know: the parent's name, the identifier and version
from an application's `Info.plist` (every bundle has `CFBundleShortVersionString` now), the time, the system's version,
how long it's been up, and an incident UUID. It writes `~/Library/Logs/DiagnosticReports/NAME-YYYY-MM-DD-HHMMSS.ips`
(mode 0600, as a Mac's are), and says so in the log. It keeps a program's newest 25: an older one goes when a newer is
written, so one that crashes over and over doesn't fill the disk.

For an application (its path is in a `.app`) it shows "NAME quit unexpectedly.": the application's icon, Ignore,
Report… (the report, in Console) and Reopen. A program with no window of its own says nothing on the screen, as on a
Mac. One window an application at a time: one that crashes again while its window is up gets its report but no second
window. The window's measures are Metrics' `crashReporter`, estimated until the VM has a Mac's to measure.

`ReportCrash --once` writes up the next crash and says where it went: for the tests.

## Console

Console's sidebar has the Mac (its log, as before) and the Reports a Mac's has: Crash Reports (`.ips` files of bug type
309), Spin Reports (`.spin`, `.hang`), Log Reports (`.log`), Diagnostic Reports (other `.ips`, `.diag`) and Mac
Analytics Data (`.core_analytics`), from `~/Library/Logs` and `/Library/Logs`. A report chosen is shown under the list,
a crash translated. Console opens `.ips` files, so Report… and a double-click in Files show one there; one from
elsewhere (Downloads, say) is shown at the top of its kind's list. A link in a reports folder is passed over, and a
kind's list has at most its newest 1000.

## Tests

- `Tests/LibDebug/TestCrashReport.cpp` (host): the kernel's format read, the `.ips` written character for character,
  read back, and translated.
- `/usr/tests/crashreport`: `/usr/tests/debuggee` crashes; the kernel's report says what and where; `crash_here` and its
  line are found through the dSYM; someone else doesn't see root's crash but sees their own; `ReportCrash --once` writes an
  `.ips` that reads back as the same crash.
- `Tests/UI/Milestones/m29-crashes.chat`: an application crashes, the window says so (a golden), Reopen opens it again,
  Report… shows both reports in Console, and Ignore puts the window away.

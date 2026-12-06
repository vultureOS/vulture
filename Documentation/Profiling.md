# Profiling

What a running process is doing, as a Mac's tools say it: the kernel watches it and says where its threads are, what it
marks with signposts and what it allocates; `sample` writes each thread's call graph; Profiler (to come) shows it all on
a timeline.

```
  process ──► kernel ──► /dev/profile ──► LibDebug (ProfileReader, ProfileSymbolizer) ──► sample ──► /tmp/NAME_DATE_XXXX.sample.txt
  (signposts,  (samples,    (records)        (names each address by its image's                    (a Mac's call graph)
   malloc)      images)                       symbols and DWARF)
```

## The kernel: `/dev/profile`

Each open of `/dev/profile` (`Kernel/Debug/Profiles.cpp`) can watch one process: `ioctl(fd, PROFILE_START, &start)`
with a `vulture_profile_start` (`Kernel/API/POSIX/profile.h`): the pid, how often to look (in microseconds, 100 to
1,000,000; 0 is 1000) and what to say (`PROFILE_EVENT_SAMPLES`, `_SIGNPOSTS`, `_ALLOCATIONS`). It's watched until the
descriptor's closed or the process ends.

Who may: the process's own person, unless it has more rights than whoever started it (set-uid or set-gid) or has said no
one may look (`ptrace(PT_DENY_ATTACH)`); and root. Not from a sandbox. It's the same rule as `ptrace(PT_ATTACH)`
(`Process::may_examine`). A process has one profile at a time: a second is EBUSY, as is a second start on one
descriptor. EPERM, ESRCH, EINVAL otherwise.

A read gives whole records, as many as fit (64 KiB at most a read), waiting for one if there are none; EMSGSIZE if not
even the next fits; 0 once the process has ended and they've all been read. `poll` says when there are some. The kernel
keeps 1 MiB of them for a reader: what a slow reader misses is counted, and a `LOST` record says how many, where.

Each record starts with its type, its size (a multiple of 8), the thread it's of, and when (nanoseconds since boot):

| Record | What it says |
|---|---|
| `PROCESS` | the pid, its parent and its program's path: at the start, and again after each exec |
| `IMAGE` | the program or the dynamic linker: how far it was moved, and its path |
| `MAPPING` | a library's code: where, from what offset in which file (each `mmap` with `PROT_EXEC`, and those there at the start) |
| `THREAD` | a thread's name, the first time it's in a record |
| `SAMPLE` | where a thread was: its program counter, then the return addresses of its stack, the innermost first (at most 128); whether it was running |
| `SIGNPOST` | an event, or the beginning or end of an interval: its ID and name |
| `ALLOCATION` | a block malloc gave out: where, how big, and the stack that asked for it |
| `FREE` | a block given back |
| `LOST` | how many records were dropped just before this, for want of room |
| `EXIT` | how the process ended: its last record |

### How a thread is seen

A thread that's running is interrupted. While a watched process runs on a processor, that processor's sample timer
(`Processor::sample_timer`, set going by the scheduler when it switches to one of its threads) fires every interval and
marks the thread; on its way back to user mode (`Process::do_work_before_user`) the thread records where it is, from
its own trap frame, reading its own stack. A thread interrupted in the kernel records where it is when it returns:
in the system call it was making.

A thread that isn't running left its registers at the top of its kernel stack. The kernel thread "sampler" reads where
they say, every interval, through the process's address space (as a debugger would), and keeps what it read only if the
thread didn't run meanwhile.

A thread that's been running all along (with a processor to itself, so never switched to) starts being looked at when
the profile does: starting one has every processor start its timer if what's running there is the process's.

Stacks are walked by their frame records, so everything is built with `-fno-omit-frame-pointer
-mno-omit-leaf-frame-pointer`: AArch64 code otherwise leaves them out of functions that call no others, and those
functions' callers would be missing. Nor is a function's frame record put off past its first instructions
(`-mllvm -enable-shrink-wrap=false`): a system call's wrapper would otherwise make the call, and wait, with its caller's
frame record still the newest, and the caller would be missing from a waiting thread's stack. A return address signed
for pointer authentication has its top 16 bits cleared.

## What a program says of itself

`<os/signpost.h>` (`Libraries/LibServices/Signpost.cpp`) has a Mac's signposts: `os_signpost_event_emit`,
`os_signpost_interval_begin` and `_end`, `os_signpost_id_generate` and `_make_with_pointer`, with the same IDs
(`OS_SIGNPOST_ID_EXCLUSIVE` and the rest). Each is one system call, `profile_event`, which the kernel drops unless the
process's profile wants signposts. A message's format and arguments are taken, and not kept yet.

With `MallocStackLogging` in its environment (anything but `0` or `NO`), as on a Mac, malloc tells the profile of each
block it gives out and each it's given back, if the profile wants allocations (`Libraries/LibC/malloc.cpp`). Without
it, malloc says nothing.

A thread's name, from `pthread_setname_np`, goes to the kernel too (`set_thread_name`, 31 bytes of it), and after exec
the one thread has the new program's name.

## LibDebug

`Debug::ProfileReader` (`Libraries/LibDebug/Profile.h`) reads the records, a read's worth at a time, into a
`Debug::Profile`: its samples, signposts, allocations (a `FREE` marks the newest of that address still out), threads
and images. `Debug::ProfileSymbolizer` names an address: its image (the program and the linker by how far they were
moved, a library by its mapping, the newest there), the function its symbol table says, demangled, and its file and
line from the DWARF in `PATH.dSYM/Contents/Resources/DWARF/NAME` beside it. A return address is looked up a byte
before, as it's the call that's wanted.

## `sample`

`sample pid|partial-name [duration [samplingInterval]] [-wait] [-mayDie] [-fullPaths] [-e] [-file filename]`
(`Utilities/bin/sample.cpp`) watches a process every `samplingInterval` milliseconds (1) for `duration` seconds (10),
or until it ends or Control-C, then writes what `Debug::format_sample_report` (`Libraries/LibDebug/SampleReport.cpp`)
makes of it to `/tmp/NAME_YYYY-MM-DD_HHMMSS_XXXX.sample.txt`, or `filename`; and without `-file`, prints it too:

```
Sampling process 42 for 1 second with 1 millisecond of run time between samples
Sampling completed, processing symbols...
Sample analysis of process 42 written to file /tmp/profilee_2026-12-05_134509_AbCd.sample.txt

Analysis of sampling profilee (pid 42) every 1 millisecond
Process:         profilee [42]
Path:            /usr/tests/profilee
...
----

Call graph:
    1010 Thread_21
    + 1010 _start  (in profilee) + 20  [0x53fa136014]
    +   1010 __libc_start  (in libSystem.B.dylib) + 116  [0x108ae591e4f4]
    +     1010 main  (in profilee) + 276  [0x53fa136314]  profilee.cpp:81
    +       987 spin_here  (in profilee) + 80  [0x53fa136050]  profilee.cpp:53
    +       23 ...
    1012 Thread_22: waiter
      1012 thread_entry  (in libSystem.B.dylib) + 88  [0x108ae5916e58]
        ...

Total number in stack (recursive counted multiple, when >=5):
...

Sort by top of stack, same collapsed (when >= 5):
        spin_here  (in profilee)        987
...

Binary Images:
        0x53fa135000 -       0x53fa138017 +profilee (0) /usr/tests/profilee
...
```

A thread's samples make a tree: a node for each address they passed through, from where the thread began inward,
with how many did, the most first. The columns of `+`, `!`, `:` and `|` (the first on a line `+`, the next `!`, and so
on round) follow a branch down: a column has one where that ancestor has more after it. "Total number in stack" is the
frames found in more than one place in the graphs, with all their samples counted; "Sort by top of stack" what the
threads were doing, a function at a time. Both list only what has at least 5. The header's footprint is the memory the
process had touched when sampling ended, and its peak the most seen while it was sampled.

Not as a Mac's yet: functions are named without their parameters' types (as in crash reports; the demangler leaves
them out); there are no dispatch queues to name; Launch Time is to the second; images have no UUIDs; `-e` opens
TextEditor.

The messages are a Mac's: "sample cannot find any existing process you have access to which has a name like 'NAME'; try
running with \`sudo\`." and "sample cannot examine process PID (NAME) for unknown reasons, even though it appears to
exist; try running with \`sudo\`."

## Tests

`Tests/LibDebug/TestSampleReport.cpp` (on the host) reads records as the kernel writes them, and checks a report's
every column. `/usr/tests/profile` profiles `/usr/tests/profilee` (unoptimized, with a .dSYM): most of the samples of
it running are in `spin_here`, called from `main`, at a line in profilee.cpp; its "waiter" thread is seen waiting, in
`waiter`; its three signposts and its allocations by `allocate_here` (the freed ones freed) are there; who may look,
and how often, is checked; and `sample` writes what a Mac's would of it, by pid and by name.

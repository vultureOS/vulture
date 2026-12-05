/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <Kernel/API/POSIX/resource.h>
#include <Kernel/API/POSIX/signal_numbers.h>
#include <Kernel/Arch/TrapFrame.h>
#include <Kernel/FileSystem/FileDescription.h>
#include <Kernel/Locking/Mutex.h>
#include <Kernel/Locking/WaitQueue.h>
#include <Kernel/Memory/AddressSpace.h>
#include <Kernel/API/POSIX/port.h>
#include <Kernel/Memory/KernelBuffer.h>
#include <Kernel/Security/Credentials.h>
#include <Kernel/Security/Sandbox.h>
#include <Kernel/Tasks/Thread.h>
#include <LibBase/OwnPtr.h>
#include <LibBase/String.h>

namespace Kernel {

class Port;
class Profile;
struct PortMessage;
namespace Net {
class Socket;
}

class TTY;
using ProcessID = i32;

// The whole program file, in memory, for exec and for crash reports.
ErrorOr<NonnullRefPtr<KernelBuffer>> read_executable(Inode&);

struct SyscallArguments {
    u64 values[6];
};

struct SignalAction {
    FlatPtr handler { VULTURE_SIG_DFL };
    u64 mask { 0 };
    u64 flags { 0 };
    FlatPtr restorer { 0 };
};

// A running program: an address space, open files, signal state and its
// threads. Parents hold a reference to each child until they reap it with
// waitpid(); a process whose threads have gone is a zombie until then.
class Process final : public RefCounted<Process> {
public:
    // The most a process could be allowed: it starts with a limit of default_open_file_limit, as on a Mac, and may raise it.
    static constexpr size_t max_open_files = 65536;
    static constexpr size_t default_open_file_limit = 256;

    // Starts `path` from the boot archive as process 1.
    [[nodiscard]] static ErrorOr<NonnullRefPtr<Process>> create_init(StringView path, Span<StringView const> arguments);

    // The process of the current thread, if it has one.
    [[nodiscard]] static Process* current();
    [[nodiscard]] static RefPtr<Process> from_pid(ProcessID);
    [[nodiscard]] static size_t count();
    // Every process, living or zombie.
    [[nodiscard]] static Vector<NonnullRefPtr<Process>> all();
    // For ps and top.
    void describe(struct vulture_process_info&);

    ~Process();

    [[nodiscard]] ProcessID pid() const { return m_pid; }
    [[nodiscard]] ProcessID parent_pid() const;
    [[nodiscard]] StringView name() const { return { m_name, m_name_length }; }
    [[nodiscard]] AddressSpace* address_space() { return m_address_space.ptr(); }
    // For another thread: it stays good, whatever exec and exit do meanwhile.
    [[nodiscard]] RefPtr<AddressSpace> address_space_reference();

    // "debug" on the kernel command line: the kernel log says what every process does.
    static void set_tracing(bool);
    [[nodiscard]] static bool is_tracing();
    [[nodiscard]] bool is_zombie() const { return m_zombie.load(MemoryOrder::Acquire); }
    // For kqueue: whether it's ended, and how; how many of a signal have been sent here; how many times it's forked or exec'd.
    [[nodiscard]] bool has_exited() const { return is_zombie(); }
    // Is it using this filesystem at all: an open file, a mapping, or somewhere under `path` as its working directory.
    [[nodiscard]] bool is_using(FileSystem const&, StringView path);
    [[nodiscard]] int exit_status() const { return m_exit_status; }
    [[nodiscard]] u32 signal_count(int signal) const { return m_signal_counts[signal].load(); }
    [[nodiscard]] u32 fork_count() const { return m_fork_count.load(); }
    [[nodiscard]] u32 exec_count() const { return m_exec_count.load(); }
    [[nodiscard]] bool is_being_killed() const;
    // Job control: the process group and session.
    [[nodiscard]] ProcessID pgid() const { return m_pgid.load(); }
    [[nodiscard]] ProcessID sid() const { return m_sid.load(); }
    [[nodiscard]] bool is_stopped() const { return m_stopped.load(); }
    // The controlling terminal, if the session has one.
    [[nodiscard]] TTY* controlling_terminal() const { return m_controlling_terminal.ptr(); }
    // The session leader takes `tty` (which must not belong to another
    // session) for the session.
    ErrorOr<void> set_controlling_terminal(TTY&);
    void lose_controlling_terminal();
    [[nodiscard]] bool is_signal_ignored_or_blocked(int signal) const;
    [[nodiscard]] Credentials const& credentials() const { return m_credentials; }
    [[nodiscard]] SandboxProfile const* sandbox() const { return m_sandbox.ptr(); }
    [[nodiscard]] bool sandbox_grants_allow(SandboxOperation, StringView what);
    // What installed application this is, or was started by; nothing, if it all came with the system.
    [[nodiscard]] StringView responsible_application() const { return m_responsible_application.view(); }
    // Security/Privacy.h: what it has been told, by service, as bits.
    [[nodiscard]] u8 privacy_allowed() const { return m_privacy_allowed; }
    [[nodiscard]] u8 privacy_denied() const { return m_privacy_denied; }
    void remember_privacy_answer(u8 bit, bool allowed)
    {
        if (allowed)
            m_privacy_allowed |= bit;
        else
            m_privacy_denied |= bit;
    }
    [[nodiscard]] u32 umask() const { return m_umask; }

    // Called when one of its threads is gone (its last reference).
    void thread_finished(Thread&);
    // A new thread of this process.
    void add_thread(Thread&);
    // Its thread with this ID, if that's still running.
    [[nodiscard]] RefPtr<Thread> thread_with_id(u64);
    // References to as many of its threads as fit: how many.
    size_t snapshot_threads(Span<RefPtr<Thread>>);

    // May this process look inside `target` (its memory, its threads): its own, unless the target has more rights
    // than whoever started it or has said no one may, or this is sandboxed; root, anything. For ptrace and profiles.
    [[nodiscard]] bool may_examine(Process const& target) const;

    // Profiling (Debug/Profiles.h): one profile at a time, from start_profile until it's stopped or the process ends.
    [[nodiscard]] bool is_profiled() const { return m_profiled.load(MemoryOrder::Relaxed); }
    [[nodiscard]] u64 profile_interval() const { return m_profile_interval.load(MemoryOrder::Relaxed); }
    [[nodiscard]] RefPtr<Profile> profile();
    ErrorOr<void> start_profile(Profile&);
    void stop_profile(Profile const&);

    // System calls (see Kernel/API/Syscalls.def).
#define SYSCALL(name, arguments) ErrorOr<FlatPtr> sys_##name(TrapFrame&, SyscallArguments const&);
#include <Kernel/API/Syscalls.def>
#undef SYSCALL

    // A page fault in user mode that the address space could not resolve
    // becomes a signal (or the end of the process).
    void handle_user_fault(TrapFrame&, FlatPtr address, AccessKind, bool permission_fault, PageFaultResult);
    // A fault other than a page fault (illegal instruction, alignment...).
    void handle_user_exception(TrapFrame&, int signal);

    // For the current thread, on the way back to user mode: is there
    // anything to do first; do it (deliver one signal, wait while the
    // process is stopped, or end the thread).
    [[nodiscard]] bool has_work_before_user() const;
    void do_work_before_user(TrapFrame&);
    // There's no more of that: anything that a signal interrupted is either to be told so by now, or to carry on.
    void finish_interrupted_syscall(TrapFrame&);
    // pthread_cancel() has got to this thread: off to where the C library said.
    void enter_cancel_handler(TrapFrame&);

    // Should the thread stop waiting and return toward user mode (it has a
    // signal to take, or must end)?
    [[nodiscard]] bool has_deliverable_signal(Thread const&) const;
    // The same for the current thread.
    [[nodiscard]] bool has_deliverable_signal() const;
    void dispatch_signal(TrapFrame&);

    // From any thread: queues `signal` for the process (any thread not
    // blocking it takes it) and interrupts that thread.
    void send_signal(int signal, vulture_siginfo const&);
    // The same for one thread of this process.
    void send_signal_to_thread(Thread&, int signal, vulture_siginfo const&);
    // To every process in the group; ESRCH if there is none.
    static ErrorOr<void> send_signal_to_group(ProcessID pgid, int signal, vulture_siginfo const&);
    [[nodiscard]] static bool group_exists_in_session(ProcessID pgid, ProcessID sid);

private:
    friend class Thread;

    Process(ProcessID, Process* parent);

    [[nodiscard]] static ErrorOr<NonnullRefPtr<Process>> create(Process* parent);
    // The process table and the parent's children list each hold a reference.
    void register_with_parent();
    void unregister_from_table();
    ErrorOr<void> exec(StringView path, Span<StringView const> arguments, Span<StringView const> environment, TrapFrame&);
    [[noreturn]] void terminate(int status);
    void report_crash(TrapFrame const&, int signal, vulture_siginfo const&);
    void force_signal(int signal, vulture_siginfo const&);
    void child_state_changed();
    // Job control: stops until SIGCONT (or SIGKILL); resumes a stopped one.
    void stop(int signal);
    void continue_running();
    void notify_parent(int code, int status);
    void wait_while_stopped(Thread const&);

    // ptrace (Syscalls/DebugCalls.cpp). The tracer gets to decide about each signal before it does anything: what's stopped here waits
    // for it, and this says what it decided (0 for nothing).
    int stop_for_tracer(TrapFrame&, int signal);
    // No longer traced, and back with its real parent. With the tree lock, as it's changing that.
    void detach_from_tracer(int signal);
    void resume_from_tracer(int signal);
    Atomic<ProcessID> m_tracer_pid { 0 };
    ProcessID m_parent_before_tracing { 0 };
    Atomic<bool> m_deny_attach { false };
    Atomic<bool> m_trace_stopped { false };
    Atomic<int> m_trace_resume_signal { 0 };
    Atomic<bool> m_trace_step { false };
    TrapFrame* m_trace_frame { nullptr };

    // RLIMIT_CORE lets it: /cores/core.PID, with what's in its memory and its registers. Whether that worked.
    [[nodiscard]] bool write_core_dump(TrapFrame const&, int signal);

    // Threads. end_other_threads() makes every other thread end and waits
    // for that; if another thread got there first, the caller ends instead.
    void end_other_threads();
    [[nodiscard]] bool must_end(Thread const&) const;
    [[noreturn]] void exit_current_thread();
    // A thread not blocking `signal` looks at its pending signals.
    void interrupt_a_thread_for(int signal);
    void reroute_pending_signals(u64 signals);
    [[nodiscard]] bool blocked_by_every_thread(int signal);

public:
    // For whoever's handling a request of this process's, with files and paths in it.
    [[nodiscard]] String current_directory();
    ErrorOr<NonnullRefPtr<FileDescription>> file(int fd);
    ErrorOr<String> copy_path_from_user(FlatPtr);

private:
    // For the *at() calls.
    ErrorOr<String> directory_for(int fd, StringView path);
    ErrorOr<String> absolute_path_for(int fd, StringView path);
    ErrorOr<FlatPtr> open_from(StringView path, StringView directory, int flags, u32 mode);

    ErrorOr<int> allocate_fd(NonnullRefPtr<FileDescription>, bool close_on_exec, int lowest = 0);
    void release_fd(int fd);
    ErrorOr<NonnullRefPtr<Net::Socket>> socket_for(int fd);
    friend class KQueue;
    ErrorOr<FlatPtr> socket_ioctl(unsigned request, FlatPtr argument);
    void set_name(StringView);

    ProcessID m_pid { 0 };
    char m_name[32] {};
    size_t m_name_length { 0 };

    // Parent, children and process table links are guarded by one global
    // lock (see Process.cpp).
    Process* m_parent { nullptr };
    IntrusiveListNode m_sibling_node;
    IntrusiveListNode m_table_node;
    IntrusiveList<Process, &Process::m_sibling_node> m_children;

    // Other processes' threads follow these two to describe this one (see describe()):
    // changes to them, and those threads taking a reference, go under this.
    SpinLock m_describe_lock;
    RefPtr<AddressSpace> m_address_space;
    // Its threads, until each ends. Lock order: m_signal_lock, then this.
    mutable SpinLock m_threads_lock;
    Thread::ProcessThreadList m_threads;
    // Thread objects not destroyed yet: threads that left the list may
    // still be on a processor, on this address space.
    Atomic<u32> m_thread_objects { 0 };
    WaitQueue m_thread_gone_wait;
    // The thread ending all the others (for exit or exec).
    Atomic<Thread*> m_ending_thread { nullptr };
    // Ports (Syscalls/PortCalls.cpp).
    ErrorOr<NonnullOwnPtr<PortMessage>> build_port_message(FlatPtr user_message, bool& move_rights, Vector<int>& sent_fds, Vector<vulture_port_region>& sent_regions);
    void finish_move(bool move_rights, Vector<int> const& sent_fds, Vector<vulture_port_region> const& sent_regions);
    ErrorOr<void> deliver_port_message(Port&, bool nonblocking, FlatPtr user_received);

    // The program's ELF file, kept for crash reports, and where it was put.
    RefPtr<KernelBuffer> m_executable;
    FlatPtr m_executable_bias { 0 };
    // The dynamic linker the program runs with, if any.
    RefPtr<KernelBuffer> m_interpreter;
    FlatPtr m_interpreter_bias { 0 };
    // Where the two are, for crash reports.
    String m_executable_path;
    String m_interpreter_path;
    // Profiling: what it's said so far goes to whoever is reading the profile.
    void record_profile_start(Profile&);
    void finish_profile(int status);
    // sys_mmap: code from the file at `path` is at [base, end).
    void note_code_mapping(FlatPtr base, FlatPtr end, u64 offset, StringView path);
    mutable SpinLock m_profile_lock;
    RefPtr<Profile> m_profile;
    Atomic<bool> m_profiled { false };
    Atomic<u64> m_profile_interval { 0 };
    // The canonical working directory.
    Mutex m_cwd_lock;
    String m_cwd;
    i64 m_start_time { 0 };
    Atomic<u64> m_exited_cpu_ticks { 0 };
    // exec() of a "#!" script nests at most this deep.
    u32 m_interpreter_depth { 0 };

    struct FileDescriptor {
        RefPtr<FileDescription> description;
        bool close_on_exec { false };
    };

    // The table of open files grows as it's needed, up to the limit. Under the lock: everything in it, and that every
    // descriptor below m_first_free_fd is in use, which is what keeps opening the ten-thousandth file from being slow.
    SpinLock m_files_lock;
    FileDescriptor* m_files { nullptr };
    size_t m_file_capacity { 0 };
    size_t m_first_free_fd { 0 };

    // What the descriptor table has room for: at least this. Not with the lock held.
    ErrorOr<void> ensure_file_capacity(size_t);
    // With the lock held: this descriptor's entry, or nullptr if the table doesn't reach it.
    [[nodiscard]] FileDescriptor* file_entry(int fd);
    // Takes it out of the table, to be dropped when the lock isn't held.
    FileDescriptor take_file_descriptor(int fd);
    // Empties the table, closing everything.
    void close_all_files();
    void close_files_on_exec();

    // setrlimit's, each as it was given. Only the number of open files and core dumps change what this kernel does.
    vulture_rlimit m_limits[VULTURE_RLIM_NLIMITS] {
        { VULTURE_RLIM_INFINITY, VULTURE_RLIM_INFINITY }, // CPU
        { VULTURE_RLIM_INFINITY, VULTURE_RLIM_INFINITY }, // FSIZE
        { VULTURE_RLIM_INFINITY, VULTURE_RLIM_INFINITY }, // DATA
        { 8 * 1024 * 1024, 64 * 1024 * 1024 }, // STACK
        { 0, VULTURE_RLIM_INFINITY }, // CORE
        { VULTURE_RLIM_INFINITY, VULTURE_RLIM_INFINITY }, // AS
        { VULTURE_RLIM_INFINITY, VULTURE_RLIM_INFINITY }, // MEMLOCK
        { VULTURE_RLIM_INFINITY, VULTURE_RLIM_INFINITY }, // NPROC
        { default_open_file_limit, VULTURE_RLIM_INFINITY }, // NOFILE
    };

    // Signals sent to the process and what each does; masks, and signals
    // sent to one thread, are the thread's (see Thread.h).
    mutable SpinLock m_signal_lock;
    Atomic<u64> m_pending_signals { 0 };
    Atomic<u32> m_signal_counts[NSIG] {};
    Atomic<u32> m_fork_count { 0 };
    Atomic<FlatPtr> m_cancel_handler { 0 };
    Atomic<u32> m_exec_count { 0 };
    SignalAction m_signal_actions[NSIG];
    vulture_siginfo m_signal_info[NSIG] {};

    // Job control.
    // sigsuspend() and sigtimedwait() wait here.
    WaitQueue m_suspend_wait;
    // alarm() and setitimer(ITIMER_REAL): SIGALRM when it fires, and again after the interval if there is one.
    Mutex m_alarm_lock;
    Timer m_alarm_timer;
    u64 m_alarm_deadline { 0 };
    u64 m_alarm_interval { 0 };
    void arm_alarm(u64 deadline);
    // setitimer(ITIMER_VIRTUAL and ITIMER_PROF), by processor time, which there's no tick to count: while either's set, a timer
    // looks at what's been used, this often. (m_alarm_lock to change them, with the timer stopped.)
    struct CpuTimer {
        u64 next { 0 }; // In ticks of processor time; none if 0.
        u64 interval { 0 };
    };
    static constexpr u64 cpu_timer_look_microseconds = 10'000;
    SpinLock m_cpu_timers_lock;
    CpuTimer m_cpu_timers[2];
    Timer m_cpu_timer_look;
    void look_at_cpu_timers();
    [[nodiscard]] u64 cpu_ticks_used();

    Credentials m_credentials;
    RefPtr<SandboxProfile> m_sandbox;
    Mutex m_sandbox_grants_lock;
    Vector<SandboxGrant> m_sandbox_grants;
    String m_responsible_application;
    u8 m_privacy_allowed { 0 };
    u8 m_privacy_denied { 0 };
    u32 m_umask { 022 };
    RefPtr<TTY> m_controlling_terminal;
    // A send right to the name service (vlaunchd), inherited across fork
    // and exec, as a Mach task's bootstrap port is.
    RefPtr<FileDescription> m_bootstrap_port;
    Atomic<ProcessID> m_pgid { 0 };
    Atomic<ProcessID> m_sid { 0 };
    Atomic<bool> m_stopped { false };
    WaitQueue m_continue_wait;
    // A stop (its signal) or a continue not yet reported by waitpid().
    Atomic<int> m_unreported_stop { 0 };
    Atomic<bool> m_unreported_continue { false };

    Atomic<bool> m_zombie { false };
    int m_exit_status { 0 };

    // Bumped when a child changes state; waitpid() sleeps on it.
    Atomic<u64> m_child_events { 0 };
    WaitQueue m_child_wait;

public:
    using TableList = IntrusiveList<Process, &Process::m_table_node>;
};

}

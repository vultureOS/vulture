/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <Kernel/API/POSIX/ptrace.h>
#include <Kernel/Arch/CPU.h>
#include <Kernel/Arch/UserContext.h>
#include <Kernel/Debug/CrashReports.h>
#include <Kernel/Debug/KernelLog.h>
#include <Kernel/Memory/UserAccess.h>
#include <Kernel/Tasks/Process.h>
#include <LibBase/New.h>
#include <LibELF/Demangle.h>
#include <LibELF/ELF.h>
#include <LibELF/Image.h>

// A crash, said twice: in the kernel's log, for whoever's looking at the console, and to /dev/crashreports, for
// ReportCrash to write up (Documentation/CrashReports.md).

namespace Kernel {

namespace {

// How far back a backtrace goes.
constexpr size_t deepest_backtrace = 32;
// The libraries a backtrace can name, and how much of them is read to; past these, an address is "??".
constexpr size_t most_libraries = 16;
constexpr size_t most_library_bytes = 16 * 1024 * 1024;
// What the top two bytes of a return address are not, when it's signed (AArch64's pointer authentication).
constexpr FlatPtr address_bits = 0x0000'ffff'ffff'ffff;

// What's written of names a program chose (its own, its path, its libraries' and their symbols'): a report is lines,
// so none of them may start another.
class PlainSink final : public FormatSink {
public:
    explicit PlainSink(FormatSink& out)
        : m_out(out)
    {
    }

    void write(StringView text) override
    {
        size_t start = 0;
        for (size_t i = 0; i < text.length(); ++i) {
            auto const c = static_cast<u8>(text[i]);
            if (c >= 0x20 && c != 0x7f)
                continue;
            m_out.write(text.substring_view(start, i - start));
            m_out.write("?"_sv);
            start = i + 1;
        }
        m_out.write(text.substring_view(start));
    }

private:
    FormatSink& m_out;
};

// Where an address is: in which image (0 the program, 1 its dynamic linker, then each library as it's come
// across) and where in that image's file.
struct Place {
    size_t image { 0 };
    u64 address_in_file { 0 };
};

class CrashSymbolizer {
public:
    CrashSymbolizer(AddressSpace& space, RefPtr<KernelBuffer> program, FlatPtr program_bias, RefPtr<KernelBuffer> linker, FlatPtr linker_bias)
        : m_space(space)
    {
        m_images[0].bias = program_bias;
        m_images[1].bias = linker_bias;
        if (program) {
            if (auto parsed = ELF::Image::parse(program->bytes()); !parsed.is_error())
                m_images[0].elf = parsed.release_value();
        }
        if (linker) {
            if (auto parsed = ELF::Image::parse(linker->bytes()); !parsed.is_error())
                m_images[1].elf = parsed.release_value();
        }
        m_count = 2;
    }

    Optional<Place> locate(FlatPtr address)
    {
        for (size_t i = 0; i < 2; ++i) {
            if (m_images[i].elf.has_value() && m_images[i].elf->contains_address(address - m_images[i].bias))
                return Place { i, address - m_images[i].bias };
        }
        auto location = m_space.file_location(address);
        if (!location.has_value() || !location->file)
            return {};
        for (size_t i = 2; i < m_count; ++i) {
            if (m_images[i].file.ptr() == location->file.ptr())
                return place_in(i, location->offset);
        }
        if (m_count == array_size(m_images))
            return {};
        auto& library = m_images[m_count];
        auto bytes = read_executable(*location->file);
        if (bytes.is_error() || m_library_bytes + bytes.value()->bytes().size() > most_library_bytes)
            return {};
        m_library_bytes += bytes.value()->bytes().size();
        auto parsed = ELF::Image::parse(bytes.value()->bytes());
        if (parsed.is_error())
            return {};
        auto const in_file = parsed.value().address_of_offset(location->offset);
        if (!in_file.has_value())
            return {};
        library.file = location->file;
        library.bytes = bytes.release_value();
        library.elf = parsed.release_value();
        library.bias = address - in_file.value();
        return Place { m_count++, in_file.value() };
    }

    [[nodiscard]] ELF::Image const* elf(size_t image) const
    {
        return image < m_count && m_images[image].elf.has_value() ? &m_images[image].elf.value() : nullptr;
    }

    [[nodiscard]] size_t count() const { return m_count; }
    [[nodiscard]] FlatPtr bias(size_t image) const { return m_images[image].bias; }

    // A library's name, as it calls itself ("libSystem.B.dylib").
    [[nodiscard]] StringView library_name(size_t image) const
    {
        auto const* image_elf = elf(image);
        auto name = image_elf ? image_elf->soname() : Optional<StringView> {};
        return name.has_value() ? name.value() : "??"_sv;
    }

private:
    Optional<Place> place_in(size_t image, u64 offset)
    {
        auto const in_file = m_images[image].elf->address_of_offset(offset);
        if (!in_file.has_value())
            return {};
        return Place { image, in_file.value() };
    }

    struct Image {
        RefPtr<Inode> file;
        RefPtr<KernelBuffer> bytes;
        Optional<ELF::Image> elf;
        FlatPtr bias { 0 };
    };

    AddressSpace& m_space;
    Image m_images[2 + most_libraries];
    size_t m_count { 0 };
    size_t m_library_bytes { 0 };
};

// A symbol's name, as people write it.
void write_name(FormatSink& sink, ELF::Symbol const& symbol)
{
    PlainSink plain(sink);
    if (!ELF::demangle(symbol.name, plain))
        plain.write(symbol.name);
}

// "name+0x14", or "??": the symbol `looked_up` is in, and how far `address_in_file` is into it.
void write_symbol(FormatSink& sink, ELF::Image const* image, u64 address_in_file, u64 looked_up)
{
    auto const symbol = image ? image->find_symbol(looked_up) : Optional<ELF::Symbol> {};
    if (!symbol.has_value()) {
        sink.write("??"_sv);
        return;
    }
    write_name(sink, symbol.value());
    format_to(sink, "+{:#x}", address_in_file - symbol->address);
}

// The lowest and highest address an image takes, in its file's terms.
void extent(ELF::Image const& image, u64& lowest, u64& highest)
{
    lowest = ~u64(0);
    highest = 0;
    for (auto const& segment : image.program_headers()) {
        if (segment.p_type != ELF::PT_LOAD)
            continue;
        lowest = min(lowest, segment.p_vaddr);
        highest = max(highest, segment.p_vaddr + segment.p_memsz);
    }
    if (lowest > highest)
        lowest = highest = 0;
}

// The frame at `address`: in the log as "  #1  0x...  main+0x40", and in the report as
// "frame ADDRESS IMAGE ADDRESS-IN-FILE OFFSET SYMBOL". A return address is looked up a byte before, in the call.
void describe_frame(CrashSymbolizer& symbolizer, FormatSink& report, size_t index, FlatPtr address)
{
    u64 const before_return = index == 0 ? 0 : 1;
    auto const place = symbolizer.locate(address - before_return);
    FixedStringBuilder<256> line;
    format_to(line, "  #{:<2} {:#018x}  ", index, address);
    if (!place.has_value()) {
        line.write("??"_sv);
        format_to(report, "frame {:#x} - 0x0 0x0 ??\n", address);
        dmesgln("{}", line.view());
        return;
    }
    u64 const in_file = place->address_in_file + before_return;
    auto const* image = symbolizer.elf(place->image);
    write_symbol(line, image, in_file, place->address_in_file);
    if (place->image == 1)
        line.write(" (dyld)"_sv);
    else if (place->image >= 2) {
        line.write(" ("_sv);
        PlainSink(line).write(symbolizer.library_name(place->image));
        line.write(")"_sv);
    }
    dmesgln("{}", line.view());

    format_to(report, "frame {:#x} {} {:#x} ", address, place->image, in_file);
    auto const symbol = image ? image->find_symbol(place->address_in_file) : Optional<ELF::Symbol> {};
    if (!symbol.has_value()) {
        report.write("0x0 ??\n"_sv);
        return;
    }
    format_to(report, "{:#x} ", in_file - symbol->address);
    write_name(report, symbol.value());
    report.write("\n"_sv);
}

// Who crashed, and why.
struct Crashed {
    ProcessID pid;
    StringView name;
    ProcessID parent;
    u32 euid;
    StringView path;
};

void describe_crash(FormatSink& out, Crashed const& who, TrapFrame const& frame, int signal, vulture_siginfo const& info)
{
    FixedStringBuilder<192> reason;
    if (signal == SIGSEGV || signal == SIGBUS || signal == SIGILL) {
        // The exception that led here, decoded like a kernel panic's.
        Arch::describe_exception(reason, frame, 0);
    } else {
        format_to(reason, "killed by signal {}", signal);
    }
    FixedStringBuilder<256> name;
    PlainSink(name).write(who.name);
    dmesgln("Process {} ({}) crashed: {}", who.pid, name.view(), reason.view());
    format_to(out, "process {} {}\nparent {}\nuser {}\npath ", who.pid, name.view(), who.parent, who.euid);
    PlainSink(out).write(who.path);
    format_to(out, "\nsignal {}\ncode {}\nexception {}\n", signal, info.si_code, reason.view());
    if (signal == SIGSEGV || signal == SIGBUS) {
        if (info.si_addr)
            dmesgln("  fault address {:p}", info.si_addr);
        // Null too: "KERN_INVALID_ADDRESS at 0x0000000000000000" is what a Mac says of the commonest crash.
        format_to(out, "address {:#x}\n", reinterpret_cast<FlatPtr>(info.si_addr));
    }
}

// The registers: to the log as a panic's are, and to the report as vulture_thread_state's words, then what the
// processor said of the fault.
void describe_state(FormatSink& out, TrapFrame const& frame)
{
    TrapFrame user_view = frame;
#if defined(__aarch64__)
    user_view.sp = frame.user_sp;
#endif
    FixedStringBuilder<2048> registers;
    Arch::dump_registers(registers, user_view);
    kernel_log().write(registers.view());
    vulture_thread_state state {};
    Arch::read_thread_state(frame, state);
    out.write("state"_sv);
    auto const* words = reinterpret_cast<u64 const*>(&state);
    for (size_t i = 0; i < sizeof(state) / sizeof(u64); ++i)
        format_to(out, " {:#x}", words[i]);
    out.write("\n"_sv);
#if defined(__aarch64__)
    format_to(out, "extra far {:#x}\nextra esr {:#x}\n", frame.far, frame.esr);
#else
    format_to(out, "extra cr2 {:#x}\nextra trap {:#x}\nextra error {:#x}\n", frame.cr2, frame.vector, frame.error_code);
#endif
}

// Each frame, by its frame pointers, as far back as they go.
void describe_backtrace(CrashSymbolizer& symbolizer, FormatSink& out, TrapFrame const& frame)
{
    dmesgln("Backtrace:");
    describe_frame(symbolizer, out, 0, frame.program_counter());
    FlatPtr frame_pointer = frame.frame_pointer();
    for (size_t index = 1; index < deepest_backtrace && frame_pointer; ++index) {
        auto record = copy_from_user<Arch::StackFrame>(frame_pointer);
        if (record.is_error() || record.value().return_address == 0)
            break;
        describe_frame(symbolizer, out, index, record.value().return_address & address_bits);
        if (record.value().previous_frame_pointer <= frame_pointer)
            break;
        frame_pointer = record.value().previous_frame_pointer;
    }
}

// Each image a frame was in: where it was put, the addresses it takes in its file, and the file (a library, by its
// own name).
void describe_images(CrashSymbolizer const& symbolizer, FormatSink& out, StringView program, StringView linker)
{
    for (size_t i = 0; i < symbolizer.count(); ++i) {
        auto const* image = symbolizer.elf(i);
        if (!image)
            continue;
        u64 lowest = 0, highest = 0;
        extent(*image, lowest, highest);
        format_to(out, "image {} {:#x} {:#x} {:#x} ", i, symbolizer.bias(i), lowest, highest);
        PlainSink(out).write(i == 0 ? program : (i == 1 ? linker : symbolizer.library_name(i)));
        out.write("\n"_sv);
    }
}

}

void Process::report_crash(TrapFrame const& frame, int signal, vulture_siginfo const& info)
{
    // What goes to /dev/crashreports, made alongside what goes to the log. (With no memory for it, only the log.)
    auto* report = new (Base::nothrow) FixedStringBuilder<CrashReports::largest>;
    FixedStringBuilder<64> discarded;
    FormatSink& out = report ? static_cast<FormatSink&>(*report) : static_cast<FormatSink&>(discarded);

    describe_crash(out, { m_pid, name(), parent_pid(), m_credentials.euid, m_executable_path.view() }, frame, signal, info);
    describe_state(out, frame);
    CrashSymbolizer symbolizer(*m_address_space, m_executable, m_executable_bias, m_interpreter, m_interpreter_bias);
    describe_backtrace(symbolizer, out, frame);
    describe_images(symbolizer, out, m_executable_path.view(), m_interpreter_path.view());

    if (report) {
        CrashReports::add(m_credentials.euid, report->view());
        delete report;
    }
}

}

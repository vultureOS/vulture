#!/usr/bin/env python3
#
# Copyright (c) 2022-2026, Krisna Pranav
#
# SPDX-License-Identifier: GPL-3.0-or-later
#
"""A manual page for every command the system installs, and a check that there is one.

Every program installed in bin, usr/bin, sbin or usr/sbin (from the CMakeLists.txt files: vulture_add_program,
vulture_add_tool and vulture_install_alias) has a page in Base/usr/share/man: man1 for /bin and /usr/bin, man8 for
/sbin and /usr/sbin, as a Mac has them. A page that's there already is left alone, so one can be written by hand and
kept; one that isn't is made from the program's own source: the comment at its top that says what it does
("// name [arguments]: what it does.") and the usage it prints. Another name for the same program (egrep, sh) is a
".so" of its page.

    Meta/make-man-pages.py           makes the pages there aren't yet
    Meta/make-man-pages.py --check   fails if a command has none (one of the host tests)
"""

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
MAN = ROOT / "Base/usr/share/man"
COMMAND_DIRECTORIES = {"bin": 1, "usr/bin": 1, "sbin": 8, "usr/sbin": 8}


def cmake_files():
    for directory in ("Utilities", "Services", "Applications", "Libraries", "Tests/Userland"):
        yield from (ROOT / directory).rglob("CMakeLists.txt")


def commands():
    """{name: (section, source file or None, alias of)} for everything installed where commands go."""
    found = {}
    output_names = {}
    programs = []
    aliases = []
    multi_call = []
    for path in cmake_files():
        text = path.read_text()
        for match in re.finditer(r"set_target_properties\((\S+)\s+PROPERTIES\s+OUTPUT_NAME\s+(\S+)\)", text):
            output_names[match.group(1)] = match.group(2)
        for match in re.finditer(r"vulture_add_program\((.*?)\)", text, re.S):
            words = match.group(1).split()
            if not words or "$" in words[0]:
                continue
            target = words[0]
            destination = words[words.index("DESTINATION") + 1] if "DESTINATION" in words else None
            sources = []
            if "SOURCES" in words:
                for word in words[words.index("SOURCES") + 1:]:
                    if word.isupper():
                        break
                    sources.append(word)
            source = next((path.parent / s for s in sources if s.endswith(".cpp") and "$" not in s), None)
            programs.append((target, destination, source))
        for match in re.finditer(r"^vulture_add_tool\(([^)]*)\)", text, re.M):
            words = match.group(1).split()
            words = [word.strip('"') for word in words]
            name, destination = words[0], words[1]
            programs.append((name, destination, path.parent / "bin" / f"{name}.cpp"))
            for i in range(2, len(words) - 1, 2):
                aliases.append((name, words[i + 1], words[i]))
        for match in re.finditer(r"^vulture_install_alias\((\S+)\s+(\S+)\s+(\S+)\)", text, re.M):
            if "$" not in match.group(0):
                aliases.append((match.group(1), match.group(2), match.group(3).strip('"')))
        # One program that's many commands (misc: true, basename, tty...): set(NAME_names name directory ...) and a loop
        # installing each, by vulture_install_alias(PROGRAM ${alias_directory} ${alias}). Each is a command of its own.
        for match in re.finditer(r"set\((\w+)_names(.*?)\)\s*while\(\1_names\).*?vulture_install_alias\((\S+)", text, re.S):
            words = [word.strip('"') for word in match.group(2).split()]
            for i in range(0, len(words) - 1, 2):
                multi_call.append((match.group(3), words[i + 1], words[i]))
    by_target = {}
    for target, destination, source in programs:
        name = output_names.get(target, target)
        by_target[target] = name
        if destination in COMMAND_DIRECTORIES:
            found[name] = (COMMAND_DIRECTORIES[destination], source, None)
    sources = {output_names.get(target, target): source for target, _, source in programs}
    for program, destination, name in multi_call:
        if destination in COMMAND_DIRECTORIES:
            found[name] = (COMMAND_DIRECTORIES[destination], sources.get(program), None)
    for program, destination, alias in aliases:
        if destination in COMMAND_DIRECTORIES:
            found[alias] = (COMMAND_DIRECTORIES[destination], None, by_target.get(program, program))
    return found


def roff(text):
    text = text.replace("\\", "\\e")
    return "\n".join(("\\&" + line if line.startswith((".", "'")) else line) for line in text.split("\n"))


def describe(name, source):
    """(what it does, in a line; what it says of itself; its usage lines), from its source."""
    text = source.read_text() if source and source.exists() else ""
    # One of a program's several commands: its own function (tool_NAME), and the comment above it.
    own = re.search(rf"((?:^//.*\n)+)int tool_{re.escape(name)}\(", text, re.M)
    if own:
        rest = text[own.end():]
        following = re.search(r"^int tool_", rest, re.M)
        text = own.group(1) + rest[: following.start() if following else len(rest)]
    lines = text.split("\n")
    block = []
    for i, line in enumerate(lines):
        stripped = line.strip()
        if not stripped.startswith("// ") or stripped.startswith("// SPDX") or "Copyright" in stripped:
            continue
        if block and not stripped[3:].startswith(name):
            continue
        # The first comment that isn't the licence's, or better, the one that starts with the command's name.
        block = []
        for following in lines[i:]:
            following = following.strip()
            if not following.startswith("//"):
                break
            block.append(following[2:].strip())
        if stripped[3:].startswith(name):
            break
    said = " ".join(part for part in block if part).strip()
    synopsis = ""
    if said.startswith(name) and ": " in said:
        synopsis, said = said.split(": ", 1)
    usages = []
    for match in re.finditer(r'"usage: ((?:[^"\\]|\\.)*)"', text):
        for part in match.group(1).split("\\n"):
            part = part.strip()
            if part and part not in usages:
                usages.append(part)
    if not usages:
        usages.append(synopsis or name)
    first = re.split(r"(?<=[.;])\s", said, maxsplit=1)[0].rstrip(".;:") if said else ""
    summary = first[0].lower() + first[1:] if first else "a command"
    return summary, said, usages


def page(name, section, source):
    summary, said, usages = describe(name, source)
    manual = "System Manager's Manual" if section == 8 else "General Commands Manual"
    out = [
        '.\\" Copyright (c) 2022-2026, Krisna Pranav',
        '.\\" SPDX-License-Identifier: GPL-3.0-or-later',
        '.\\" Made by Meta/make-man-pages.py from what its source says of it: change it as you like, and it will be kept.',
        f'.TH {name.upper()} {section} "December 2026" "vultureOS" "{manual}"',
        ".SH NAME",
        f"{roff(name)} \\- {roff(summary)}",
        ".SH SYNOPSIS",
    ]
    for i, usage in enumerate(usages):
        if i:
            out.append(".br")
        out.append(roff(usage))
    out.append(".SH DESCRIPTION")
    out.append(roff(said) if said else f"The {roff(name)} command.")
    return "\n".join(out) + "\n"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true", help="only say which commands have no page")
    arguments = parser.parse_args()
    found = commands()
    missing = []
    made = 0
    for name, (section, source, alias_of) in sorted(found.items()):
        path = MAN / f"man{section}" / f"{name}.{section}"
        if path.exists():
            continue
        if arguments.check:
            missing.append(f"{name}({section})")
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        if alias_of:
            real_section = found.get(alias_of, (section,))[0]
            path.write_text(f".so man{real_section}/{alias_of}.{real_section}\n")
        else:
            path.write_text(page(name, section, source))
        made += 1
    if arguments.check:
        print(f"man-pages: {len(found)} commands, {len(found) - len(missing)} with a page")
        for name in missing:
            print(f"man-pages: FAIL: no page for {name}", file=sys.stderr)
        if missing:
            return 1
        print("man-pages: every command has a page")
        return 0
    print(f"man-pages: made {made} of {len(found)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

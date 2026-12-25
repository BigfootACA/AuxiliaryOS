#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Refuse tables of plain numbers in the source that belong in a file.

A picture, a font or a firmware blob typed as a C array cannot be edited or
compared. It is kept as the file it is and included with .incbin. This finds
arrays of integers whose initializer spells out more than 256 bytes of
constants, strings of that many escaped bytes and runs of data directives in
assembly. A table that is code after all, a CRC table for one, is listed with
its reason in check-data-tables.allow.

libs/ holds other projects' source and is left alone.
"""

import argparse
from concurrent.futures import ProcessPoolExecutor
from itertools import repeat
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

LIMIT = 256
SUFFIXES = (".c", ".h", ".cc", ".cpp", ".hpp", ".inc", ".S", ".s")
SKIPPED = ("libs/",)

SIZES = {"char": 1, "bool": 1, "_Bool": 1, "short": 2, "int": 4, "unsigned": 4, "signed": 4,
         "long": 8, "size_t": 8, "ssize_t": 8, "uintptr_t": 8, "intptr_t": 8, "wchar_t": 4,
         "UINT8": 1, "INT8": 1, "CHAR8": 1, "BOOLEAN": 1, "UINT16": 2, "INT16": 2, "CHAR16": 2,
         "UINT32": 4, "INT32": 4, "UINT64": 8, "INT64": 8, "UINTN": 8}
FIXED = re.compile(r"(?:u?int|__[usbl]e?|[usbl]e?)(8|16|32|64)(?:_t)?$")

NUMBER = r"(?:0[xX][0-9a-fA-F]+|0[bB][01]+|\d+)[uUlL]*"
CHARACTER = r"L?'(?:\\(?:x[0-9a-fA-F]+|[0-7]{1,3}|.)|[^'\\\n])'"
ELEMENT = re.compile(rf"\s*(?:\[[^\]]*\]\s*=\s*)?(?:\(\s*\w+(?:\s+\w+)*\s*\)\s*)?[-~+]?\s*(?:{NUMBER}|{CHARACTER})\s*$")
# The start of an initializer or of a compound literal, and what stands before it.
OPENING = re.compile(r"=\s*\{|\]\s*\)\s*\{")
DECLARATION = re.compile(r"[\w\s*]*?(\w+)\s*\[")
FIELD = re.compile(r"(?:\.\s*(\w+)\s*(?:\[[^\]]*\]\s*)*=\s*)?\{([^{};\"]*)\}")
# What a number in a list ends with.
LAST = re.compile(r"[\da-fA-FuUlL']\s*,")
CALL = re.compile(r"\b[A-Za-z_]\w*\s*\([^()]*\)")
ESCAPE = re.compile(r"\\(?:x[0-9a-fA-F]+|[0-7]{1,3})")
STRINGS = re.compile(r'"(?:\\.|[^"\\\n])*"(?:\s*"(?:\\.|[^"\\\n])*")*')
NAMED = re.compile(r"(\w+)\s*(?:\[[^\]]*\]\s*)?=\s*\{?\s*$")
COMMENT = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'|/\*.*?\*/|//[^\n]*', re.S)
DIRECTIVE = re.compile(r"\s*\.(byte|2byte|hword|short|half|4byte|word|long|int|inst|8byte|quad|xword|dword)\b(.*)$")
WIDTHS = {"byte": 1, "2byte": 2, "hword": 2, "short": 2, "half": 2, "8byte": 8, "quad": 8, "xword": 8, "dword": 8}


def element_size(words):
    """Bytes of an element of this type, 0 when it is no plain integer."""
    size = 0
    for word in words.split():
        fixed = FIXED.match(word)
        found = int(fixed.group(1)) // 8 if fixed else SIZES.get(word, 0)
        if found and word == "int" and size:
            found = size
        size = found or size
    return size


def without_comments(text):
    """The same text, same lines, without comments and preprocessor lines."""
    def blank(match):
        found = match.group()
        return found if found[0] in "\"'" else "\n" * found.count("\n") or " "
    text = COMMENT.sub(blank, text)
    return re.sub(r"^[ \t]*#(?:[^\n]*\\\n)*[^\n]*", lambda m: "\n" * m.group().count("\n"), text, flags=re.M)


def closing(text, start):
    """Where the brace opened before start is closed."""
    depth = 1
    for match in re.compile(r"[{}]|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])+'").finditer(text, start):
        depth += {"{": 1, "}": -1}.get(match.group(), 0)
        if not depth:
            return match.start()
    return len(text)


def constants(body):
    """How many elements are plain numbers; what a macro makes of its arguments is code."""
    while "(" in body:
        body, calls = CALL.subn("call", body)
        if not calls:
            break
    return sum(1 for part in re.split(r"[,{}]", body) if ELEMENT.match(part))


def tables(path, text):
    """(line, name, bytes) of every table of constants over the limit."""
    found = []
    # Most files have no such lists at all.
    escapes = text.count("\\") > LIMIT
    if not escapes and len(LAST.findall(text)) <= LIMIT // 8:
        return found
    text = without_comments(text)

    def report(at, name, size):
        found.append((text.count("\n", 0, at) + 1, name, size))
    if path.endswith((".S", ".s")):
        name, first, size = "?", 0, 0
        for number, line in enumerate(text.split("\n") + ["end:"], 1):
            label = re.match(r"\s*([\w.$]+):", line)
            data = DIRECTIVE.match(line[label.end():] if label else line)
            if label or (not data and line.strip()):
                if size > LIMIT:
                    found.append((first, name, size))
                size = 0
                name = label.group(1) if label else name
            if data:
                first = first if size else number
                size += WIDTHS.get(data.group(1), 4) * sum(
                    1 for part in data.group(2).split(",") if ELEMENT.match(part))
        return found
    typed = []
    for match in OPENING.finditer(text):
        if typed and match.start() < typed[-1][1]:
            continue
        before = text[max(0, match.start() - 300):match.start()]
        if match.group().startswith("="):
            before = before[max(before.rfind(end) for end in ";{}") + 1:]
            declared = DECLARATION.match(before)
            if not declared:
                continue
            name, words = declared.group(1), before[:declared.start(1)]
            at = match.start() - len(before) + declared.start(1)
        else:
            name, words, at = "literal", before[before.rfind("(") + 1:].split("[")[0], match.start()
        size = element_size(words)
        if not size:
            continue
        end = closing(text, match.end())
        typed.append((match.start(), end))
        size *= constants(text[match.end():end])
        if size > LIMIT:
            report(at, name, size)
    # The field of a structure does not say its type here: at least a byte each.
    for match in FIELD.finditer(text):
        size = constants(match.group(2)) if match.group(2).count(",") >= LIMIT else 0
        if size > LIMIT and not any(start <= match.start() <= end for start, end in typed):
            report(match.start(), match.group(1) or "initializer", size)
    for match in STRINGS.finditer(text) if escapes else ():
        size = len(ESCAPE.findall(match.group()))
        if size > LIMIT:
            named = NAMED.search(text[max(0, match.start() - 200):match.start()])
            report(match.start(), named.group(1) if named else "string", size)
    return found


def sources(top):
    """What git tracks or would, else every file that is there."""
    listed = subprocess.run(["git", "-C", top, "ls-files", "-z", "-co", "--exclude-standard"],
                            capture_output=True, check=False)
    if not listed.returncode:
        names = listed.stdout.decode().split("\0")
    else:
        names = [os.path.relpath(os.path.join(root, name), top).replace(os.sep, "/")
                 for root, _, files in os.walk(top) for name in files]
    return sorted({name for name in names if name.endswith(SUFFIXES) and not name.startswith(SKIPPED)})


def allowed(path):
    entries = {}
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split(None, 2)
        if len(fields) != 3:
            raise SystemExit(f"{path}:{number}: a table is listed as <file> <name> <reason>")
        entries[fields[0], fields[1]] = number
    return entries


def scan(top, name):
    """The tables of one file, none if it is gone or a link to nowhere."""
    try:
        return name, tables(name, Path(top, name).read_text(encoding="utf-8", errors="replace"))
    except (FileNotFoundError, IsADirectoryError):
        return name, []


def changed(top, name, since):
    try:
        return os.stat(Path(top, name)).st_ctime_ns >= since
    except FileNotFoundError:
        return False


def check(top, allow, since=0):
    """What is wrong; with since, only in the files that changed or came after that time."""
    entries = allowed(allow)
    failures, used = [], set()
    names = [name for name in sources(top) if changed(top, name, since)]
    if len(names) < 200:
        results = [scan(top, name) for name in names]
    else:
        with ProcessPoolExecutor() as pool:
            results = list(pool.map(scan, repeat(top), names, chunksize=32))
    for name, found in results:
        for line, table, size in found:
            if (name, table) in entries:
                used.add((name, table))
            else:
                failures.append(f"{name}:{line}: {table} spells out {size} bytes of data: keep them in a file and "
                                f".incbin it, or list the table with a reason in {allow.name}")
    if not since:
        failures += [f"{allow.name}:{entries[entry]}: {entry[0]} has no table {entry[1]} over {LIMIT} bytes any more"
                     for entry in entries if entry not in used]
    return failures


def self_test():
    row = "0x12,0xff,3,'a',"
    big, small = row * 65, row * 64
    cases = [
        ("bytes", "a.c", f"static const uint8_t t[]={{{big}}};", [("t", 260)]),
        ("exactly the limit", "a.c", f"static const uint8_t t[256]={{{small}}};", []),
        ("words", "a.c", f"const unsigned int t[] __aligned(8) = {{{row * 17}}};", [("t", 272)]),
        ("rows and designators", "a.h", "u16 t[2][99]={{" + "[1]=1," * 70 + "},{" + "-2," * 70 + "}};", [("t", 280)]),
        ("comments and conditions", "a.c",
         f"uint8_t t[]={{\n#if X\n{big[:512]}/* 1,2 */\n#endif\n{big[512:]}}};", [("t", 260)]),
        ("a literal", "a.c", f"f((const uint8_t[]){{{big}}});", [("literal", 260)]),
        ("a field", "a.c", f"struct s v={{.n=1,.edid={{{big}}}}};", [("edid", 260)]),
        ("names are code", "a.c", "static const uint16_t t[]={" + "KEY_A,KEY_B," * 200 + "};", []),
        ("macros are code", "a.c", "static const int t[]={" + "AT(ID,1,2),AT(ID2,(3),4)," * 90 + "};", []),
        ("register writes are code", "a.c", "static const struct reg t[]={" + "{0x10,0x20}," * 200 + "};", []),
        ("escaped bytes", "a.c",
         'static const char t[]="' + r"\x00\377" * 64 + '"\n"' + r"\x01" * 129 + '";', [("t", 257)]),
        ("text", "a.c", 'static const char t[]="' + r"line\n" * 200 + '";', []),
        ("assembly", "a.S", "t:\n" + "\t.byte 1,2,3,4\n" * 65 + "u:\n\t.word 1\n", [("t", 260)]),
        ("assembly with names", "a.S", "t:\n" + "\t.quad handler,0\n" * 32, []),
        ("commented out", "a.c", f"/* uint8_t t[]={{{big}}}; */ int a[]={{{'1,' * 40}}};", []),
    ]
    failures = 0
    for what, name, text, expected in cases:
        found = [(table, size) for _, table, size in tables(name, text)]
        if found != expected:
            print(f"FAIL: {what}: {found} instead of {expected}")
            failures += 1
    with tempfile.TemporaryDirectory() as directory:
        top = Path(directory)
        (top / "libs").mkdir()
        (top / "a.c").write_text(f"\nuint8_t t[]={{{big}}};\n")
        (top / "libs/b.c").write_text(f"uint8_t t[]={{{big}}};\n")
        allow = top / "allow"
        for what, listed, expected in (
                ("an unlisted table fails with its place", "", ["a.c:2: t spells"]),
                ("a listed one passes", "# why\na.c t a CRC table\n", []),
                ("an entry without a table fails", "a.c t a CRC table\na.c u gone\n", ["allow:2: a.c has no table u"])):
            allow.write_text(listed)
            found = check(top, allow)
            if len(found) != len(expected) or not all(a.startswith(b) for a, b in zip(found, expected)):
                print(f"FAIL: {what}: {found}")
                failures += 1
        allow.write_text("")
        changed = os.stat(top / "a.c").st_ctime_ns
        for what, since, expected in (("a file that changed is looked at", changed, 1),
                                      ("one that did not is left out", changed + 1, 0)):
            found = check(top, allow, since)
            if len(found) != expected:
                print(f"FAIL: {what}: {found}")
                failures += 1
        allow.write_text("a.c t\n")
        try:
            check(top, allow)
            print("FAIL: an entry without a reason passes")
            failures += 1
        except SystemExit:
            pass
    print(f"data table check: {len(cases) + 6} cases, {failures} failures")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("top", nargs="?", default=Path(__file__).resolve().parent.parent, type=Path)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--stamp", type=Path, help="look only at what changed since this file, and renew it")
    args = parser.parse_args()
    if args.self_test:
        return bool(self_test())
    allow = args.top / "utils/check-data-tables.allow"
    began, since = time.time_ns(), 0
    if args.stamp and args.stamp.exists():
        since = args.stamp.stat().st_mtime_ns
        # Another rule or another list is one for every file.
        if max(path.stat().st_ctime_ns for path in (allow, Path(__file__))) >= since:
            since = 0
    failures = check(args.top, allow, since)
    for failure in failures:
        print(failure, file=sys.stderr)
    if args.stamp and not failures:
        args.stamp.touch()
        os.utime(args.stamp, ns=(began, began))
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())

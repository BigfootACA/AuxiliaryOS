#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check ARM aliases, ARM32 registrations and untagged syscall numbers."""

import argparse
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess


def arm_includes(source):
    return [
        "-I" + str(source / "include"),
        "-I" + str(source / "include/arch/arm"),
    ]


def legacy_decoder(parent):
    arm_number = parent / "kernel/task/syscall/arm-number.h"
    if arm_number.exists():
        text = arm_number.read_text()
        match = re.search(
            r"static uint32_t arm_eabi_syscall_number\(uint32_t nr\)\n"
            r"\{.*?\n\}",
            text,
            re.S,
        )
        if match:
            return ("typedef uint32_t uintn_t;\n"
                    "#include<arch/arm/arm-syscall-nr.h>\n" +
                    match[0].replace("arm_eabi_syscall_number(",
                                     "parent_number("))
    entry = (parent / "kernel/task/syscall/entry.c").read_text()
    match = re.search(
        r"#if defined\(HAVE_cpu_context_arm\)\n"
        r"(typedef enum arm_eabi_kexec_number.*?)\n#endif\n\n"
        r"bool syscall_handle",
        entry,
        re.S,
    )
    if not match:
        raise SystemExit("parent archive has no original ARM decoder")
    return ("typedef uint32_t uintn_t;\n" +
            match[1].replace("arm_eabi_syscall_number(", "parent_number("))


def preprocess(cc, flags, source):
    return subprocess.check_output(
        cc + flags + ["-E", "-x", "c", "-U__x86_64__", "-"],
        input=source, text=True,
    )


def arm32_registrations(source, build):
    checkout = Path(__file__).resolve().parents[1]
    commands = {}
    for line in (build / "commands.lst").read_text().splitlines():
        path, _, command = line.partition(" ")
        if path.startswith("kernel/") and path.endswith(".c"):
            commands[path] = shlex.split(command)[1:]

    registered = set()
    declaration = re.compile(
        r"static const syscall_entry syscall_(internal_)?entry_\w+\s*="
        r"\s*\{\s*\.number\s*=\s*\(\s*(\d+)\s*\)",
    )
    for path, command in sorted(commands.items()):
        if not re.search(r"\bREGISTER_SYSCALL(?:_\w+)?\(",
                         (source / path).read_text()):
            continue
        compiler, *flags = command[:command.index("-c")]
        flags = [
            f.replace(str(checkout), str(source), 1)
            if f.startswith(f"-I{checkout}/") else f
            for f in flags if f not in ("-MMD", "-MP")
        ]
        listing = subprocess.check_output(
            [compiler, "-E", "-P"] + flags +
            ["-include", "defines.h", "-dD", path],
            cwd=source, text=True,
        )
        if not re.search(r"^#define WORD_SIZE 4$", listing, re.M):
            raise SystemExit(f"not an ARM32 compiler command: {path}")
        registered.update((int(number), bool(internal))
                          for internal, number in declaration.findall(listing))
    if not registered:
        raise SystemExit("no ARM32 syscall registrations")
    return ", ".join(f"{{ {number}, {int(internal)} }}"
                     for number, internal in sorted(registered))


def arm32_entry_test(source, build, output, cc, runner, sysroot):
    checkout = Path(__file__).resolve().parents[1]
    commands = {}
    for line in (build / "commands.lst").read_text().splitlines():
        path, _, command = line.partition(" ")
        if path == "kernel/task/syscall/entry.c":
            commands[path] = shlex.split(command)[1:]
    if "kernel/task/syscall/entry.c" not in commands:
        raise SystemExit("ARM32 build has no entry.c compile command")
    command = commands["kernel/task/syscall/entry.c"]
    compiler, *flags = command[:command.index("-c")]
    flags = [
        f.replace(str(checkout), str(source), 1)
        if f.startswith(f"-I{checkout}/") else f
        for f in flags if f not in ("-MMD", "-MP")
    ]
    # The harness links against the distribution ARM32 libc, so compile the
    # production entry with that ABI instead of the kernel's soft-float flags.
    flags = [
        f for f in flags
        if not f.startswith(("-mfloat-abi=", "-mfpu=", "-mcpu=", "-marm",
                             "-mthumb", "-fshort-wchar", "-fno-short-enums"))
    ]
    entry = output / "arm-entry.o"
    binary = output / "arm-entry-abi"
    harness = Path(__file__).resolve().parents[1] / "utils/arm32/entry-abi.c"
    subprocess.run(
        [cc, "-std=gnu11"] + flags + [
            "-c", str(source / "kernel/task/syscall/entry.c"), "-o", str(entry),
        ],
        check=True,
    )
    subprocess.run(
        [cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fno-pie",
         "-no-pie", str(harness), str(entry), "-o", str(binary)],
        check=True,
    )
    argv = shlex.split(runner)
    if sysroot:
        argv += ["-L", sysroot]
    argv.append(str(binary))
    result = subprocess.run(argv, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, check=False)
    print(result.stdout, end="")
    return result.returncode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="tree to test")
    parser.add_argument("output", type=Path)
    parser.add_argument("--arm32-build", type=Path, required=True,
                        help="ARM32 build directory with commands and config")
    parser.add_argument("--parent", type=Path, required=True,
                        help="archive containing the original ARM decoder")
    parser.add_argument("--arm32-cc", default=os.environ.get("ARM32_CC"),
                        help="ARM32 Linux cross compiler for the entry check")
    parser.add_argument("--arm32-runner",
                        default=os.environ.get("ARM32_RUNNER", "qemu-arm"),
                        help="runner for the compiled ARM32 entry check")
    parser.add_argument("--arm32-sysroot",
                        default=os.environ.get(
                            "ARM32_SYSROOT", "/usr/arm-linux-gnueabihf"
                        ),
                        help="sysroot passed to qemu-arm")
    args = parser.parse_args()
    source = args.source.resolve()
    parent = args.parent.resolve()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)

    cc = shlex.split(os.environ.get("HOSTCC", "cc"))
    table_dir = Path(__file__).resolve().parents[1] / "kernel/task/syscall"
    table = (table_dir / "arm-eabi-aliases.h").read_text()
    names = re.findall(r"^ARM_EABI_ALIAS\((\w+),", table, re.M)
    header = (source / "include/stdc/sys/syscall.h").read_text()
    arm = header.split("#elif defined(__arm__)", 1)[1].split("#else", 1)[0]
    public = set(re.findall(r"^#define SYS_(\w+)\s", arm, re.M))
    if not names or len(names) != len(set(names)) or set(names) != public:
        raise SystemExit("ARM alias table and userspace header names differ")

    # Use the arch-specific userspace macro values, with native IDs kept
    # out of this translation unit to avoid redefining SYS_*.
    user = preprocess(
        cc, arm_includes(source) + [
            "-P", "-D__arm__", "-I" + str(source / "include/stdc"),
            "-I" + str(table_dir),
        ],
        """#include <sys/syscall.h>
#define ARM_EABI_ALIAS(name, eabi, native) SYS_##name,
#include "arm-eabi-aliases.h"
""",
    )
    macros = preprocess(
        cc, arm_includes(source) + ["-dM"],
        "#include <kernel/task/syscall.h>\n",
    )
    native = {
        int(n) for n in re.findall(r"^#define SYS_\w+\s+(\d+)$", macros, re.M)
    }
    if not native:
        raise SystemExit("no native syscall IDs in the kernel header")
    # Cover the entire legacy number space too, including holes.
    untagged = ", ".join(map(str, sorted(native | set(range(512)))))
    registered = arm32_registrations(source, args.arm32_build.resolve())

    oracle = output / "parent-number.c"
    oracle.write_text(
        "#include <stdint.h>\n#undef __x86_64__\n"
        "#include <kernel/task/syscall.h>\n" + legacy_decoder(parent) +
        "\nuint32_t untagged_before(uint32_t nr)\n"
        "{\n    return parent_number(nr);\n}\n",
        encoding="utf-8",
    )
    fixture = output / "arm-syscall-numbers.c"
    if source == parent:
        decoder = "#define arm_eabi_syscall_number untagged_before"
    else:
        decoder = '#include "arm-number.h"'
    fixture.write_text(
        """#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>

#undef __x86_64__
#include <kernel/task/syscall.h>
extern uint32_t untagged_before(uint32_t nr);
""" + decoder + """
#define ARM_EABI_ALIAS(name, eabi, native) { #name, eabi, SYS_##native },
static const struct {
    const char *name;
    uint32_t eabi, target;
} aliases[] = {
#include "arm-eabi-aliases.h"
};
#undef ARM_EABI_ALIAS

static const uint32_t calls[] = {
""" + user + """};
static const uint32_t untagged[] = {
""" + untagged + """};

static const struct {
    uint32_t number;
    bool internal;
} registrations[] = {
""" + registered + """};

#define COUNT(a) (sizeof(a) / sizeof(*(a)))
_Static_assert(COUNT(aliases) == COUNT(calls), "alias count mismatch");

static bool arm_has_registration(uint32_t nr)
{
    bool internal = nr >= SYS_compat_socket_send &&
                    nr <= SYS_compat_recvmmsg_time32;
#ifndef SYS_compat_arm_fstatat64
#define SYS_compat_arm_fstatat64 65600
#endif
    internal |= nr == SYS_compat_arm_fstatat64;
#ifndef SYS_compat_pselect6_time32
#define SYS_compat_pselect6_time32 65601
#endif
    internal |= nr == SYS_compat_pselect6_time32;
    for (size_t i = 0; i < COUNT(registrations); ++i)
        if (registrations[i].number == nr &&
            registrations[i].internal == internal)
            return true;
    return false;
}

int main(void)
{
    unsigned alias_fail = 0, native_fail = 0, registration_fail = 0;
    for (size_t i = 0; i < COUNT(aliases); ++i) {
        uint32_t got = arm_eabi_syscall_number(calls[i]);
        uint32_t number = aliases[i].eabi;
#ifdef ARM_EABI_SYSCALL_BASE
        number = ARM_EABI_SYSCALL(number);
#endif
        if (calls[i] != number || got != aliases[i].target) {
            printf("FAIL %s EABI %u: input %u (expected %u) mapped to %u, "
                   "expected %u\\n", aliases[i].name, aliases[i].eabi,
                   calls[i], number, got, aliases[i].target);
            ++alias_fail;
        }
        if (!arm_has_registration(got)) {
            printf("FAIL %s EABI %u: dispatch ID %u is unregistered "
                   "on ARM32\\n",
                   aliases[i].name, aliases[i].eabi, got);
            ++registration_fail;
        }
    }
    for (size_t i = 0; i < COUNT(untagged); ++i) {
        uint32_t got = arm_eabi_syscall_number(untagged[i]);
        uint32_t want = untagged_before(untagged[i]);
        if (untagged[i] == 327) {
            want = SYS_compat_arm_fstatat64;
            if (!arm_has_registration(want)) {
                puts("FAIL EABI fstatat64: no ARM32 compat registration");
                ++registration_fail;
            }
        }
        if (got != want) {
            printf("FAIL untagged %u: mapped to %u, expected %u\\n",
                   untagged[i], got, want);
            ++native_fail;
        }
    }
    printf("ARM EABI aliases: %zu passed, %u failed (%zu total)\\n",
           COUNT(aliases) - alias_fail, alias_fail, COUNT(aliases));
    printf("ARM32 alias registrations: %zu passed, %u failed (%zu total)\\n",
           COUNT(aliases) - registration_fail, registration_fail,
           COUNT(aliases));
    printf("ARM untagged numbers: %zu passed, %u failed (%zu total)\\n",
           COUNT(untagged) - native_fail, native_fail, COUNT(untagged));
    printf("ARM syscall checks: %zu passed, %u failed\\n",
           2 * COUNT(aliases) + COUNT(untagged) - alias_fail - native_fail -
               registration_fail,
           alias_fail + native_fail + registration_fail);
    return alias_fail || native_fail || registration_fail;
}
""",
        encoding="utf-8",
    )
    flags = ["-std=c11", "-Wall", "-Wextra", "-Werror"]
    obj = output / "parent-number.o"
    binary = output / "arm-syscall-numbers"
    subprocess.run(cc + flags + arm_includes(parent) + [
        "-I" + str(parent / "kernel/task/syscall"),
        "-c", str(oracle), "-o", str(obj),
    ], check=True)
    subprocess.run(
        cc + flags + arm_includes(source) + [
            "-I" + str(source / "kernel/task/syscall"), "-I" + str(table_dir),
            str(fixture), str(obj), "-o", str(binary),
        ],
        check=True,
    )
    result = subprocess.run([binary], check=False).returncode
    if args.arm32_cc:
        ccpath = shutil.which(args.arm32_cc)
        if not ccpath:
            raise SystemExit(f"ARM32 compiler not found: {args.arm32_cc}")
        if shlex.split(args.arm32_runner) and not shutil.which(
                shlex.split(args.arm32_runner)[0]):
            raise SystemExit(f"ARM32 runner not found: {args.arm32_runner}")
        entry_result = arm32_entry_test(
            source, args.arm32_build.resolve(), output, ccpath,
            args.arm32_runner, args.arm32_sysroot,
        )
        if entry_result:
            result = entry_result
    return result


if __name__ == "__main__":
    raise SystemExit(main())

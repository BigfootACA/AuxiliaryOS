#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Reject kernel relocations the early boot relocator cannot apply.

The kernel relocates itself before any console exists and freezes the CPU on a
relocation it does not know. A reference to an undefined or weak symbol from a
production object (typically a test-only hook) shows up as one of them.
"""

import struct
import sys
from pathlib import Path

EM_ARM = 40
EM_X86_64 = 62
EM_AARCH64 = 183
EM_RISCV = 243
SHT_RELA = 4
SHT_REL = 9
SHF_ALLOC = 2
SHT_SYMTAB = 2
SHT_DYNSYM = 11
# The relocation types each architecture's early relocator applies. RISC-V
# has no relocator, so a relocated RISC-V kernel would run unrelocated.
SUPPORTED = {
    EM_ARM: ("R_ARM_RELATIVE", {23}),
    EM_X86_64: ("R_X86_64_RELATIVE", {8}),
    EM_AARCH64: ("R_AARCH64_RELATIVE", {1027}),
    EM_RISCV: ("no relocation at all", set()),
}


def sections(data, endian, bits):
    if bits == 32:
        shoff, = struct.unpack_from(endian + "I", data, 32)
        shentsize, shnum = struct.unpack_from(endian + "HH", data, 46)
        fmt = endian + "IIIIIIIIII"
    else:
        shoff, = struct.unpack_from(endian + "Q", data, 40)
        shentsize, shnum = struct.unpack_from(endian + "HH", data, 58)
        fmt = endian + "IIQQQQIIQQ"
    result = []
    for index in range(shnum):
        name, kind, flags, addr, offset, size, link, info, align, entsize = \
            struct.unpack_from(fmt, data, shoff + index * shentsize)
        result.append((kind, flags, offset, size, link, entsize))
    return result


def symbol_name(data, endian, bits, table, index):
    offset, link = table[2], table[4]
    entry = offset + index * (16 if bits == 32 else 24)
    name, = struct.unpack_from(endian + "I", data, entry)
    start = SECTIONS[link][2] + name
    end = data.index(b"\0", start)
    return data[start:end].decode("ascii", "replace") or "(section)"


def main():
    global SECTIONS
    path = sys.argv[1]
    data = Path(path).read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        print(f"{path}: not an ELF file", file=sys.stderr)
        return 1
    bits = 32 if data[4] == 1 else 64
    endian = "<" if data[5] == 1 else ">"
    machine, = struct.unpack_from(endian + "H", data, 18)
    if machine not in SUPPORTED:
        print(f"{path}: no relocation rules for ELF machine {machine}; add them to "
              "utils/check-kernel-relocations.py", file=sys.stderr)
        return 1
    allowed_name, allowed = SUPPORTED[machine]
    type_mask = 0xFF if bits == 32 else 0xFFFFFFFF
    SECTIONS = sections(data, endian, bits)
    bad = []
    for kind, flags, offset, size, link, entsize in SECTIONS:
        if kind not in (SHT_REL, SHT_RELA) or not flags & SHF_ALLOC:
            continue
        step = entsize or {(32, SHT_REL): 8, (32, SHT_RELA): 12,
                           (64, SHT_REL): 16, (64, SHT_RELA): 24}[(bits, kind)]
        symtab = SECTIONS[link] if 0 < link < len(SECTIONS) else None
        if not symtab or symtab[0] not in (SHT_SYMTAB, SHT_DYNSYM):
            symtab = next((s for s in SECTIONS if s[0] == SHT_SYMTAB), None)
        for at in range(offset, offset + size, step):
            if bits == 32:
                where, info = struct.unpack_from(endian + "II", data, at)
                reloc, symbol = info & type_mask, info >> 8
            else:
                where, info = struct.unpack_from(endian + "QQ", data, at)
                reloc, symbol = info & type_mask, info >> 32
            if reloc in allowed:
                continue
            name = "(none)"
            if symbol and symtab:
                name = symbol_name(data, endian, bits, symtab, symbol)
            bad.append((reloc, name, where))
    if not bad:
        return 0
    print(f"{path}: {len(bad)} relocation(s) the early boot relocator cannot apply "
          f"(accepted: {allowed_name}):", file=sys.stderr)
    for reloc, name, where in bad[:10]:
        print(f"  type {reloc} against '{name}' at {where:#x}", file=sys.stderr)
    print("A weak or undefined reference from production code, such as a test-only "
          "hook, leaves one of these behind; define the symbol or compile the "
          "reference out of non-selftest builds.", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())

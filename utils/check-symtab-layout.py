#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check that the two kernel links agree on symbol layout."""

import struct
import sys
from pathlib import Path


class ElfError(Exception):
    pass


class Elf:
    def __init__(self, path):
        self.path = path
        self.data = Path(path).read_bytes()
        data = self.data
        size = len(data)
        if size < 16 or data[:4] != b"\x7fELF":
            raise ElfError(f"{path}: not an ELF file")
        elf_class, encoding = data[4], data[5]
        if elf_class not in (1, 2) or encoding not in (1, 2):
            raise ElfError(f"{path}: unsupported ELF class or byte order")
        self.endian = "<" if encoding == 1 else ">"
        self.bits = 32 if elf_class == 1 else 64
        ehdr_size = 52 if self.bits == 32 else 64
        if size < ehdr_size:
            raise ElfError(f"{path}: truncated ELF header")
        if self.bits == 32:
            shoff, = struct.unpack_from(self.endian + "I", data, 32)
            shentsize, shnum, shstrndx = struct.unpack_from(
                self.endian + "HHH", data, 46)
        else:
            shoff, = struct.unpack_from(self.endian + "Q", data, 40)
            shentsize, shnum, shstrndx = struct.unpack_from(
                self.endian + "HHH", data, 58)
        self.sh_fmt = self.endian + (
            "IIIIIIIIII" if self.bits == 32 else "IIQQQQIIQQ")
        self.sym_fmt = self.endian + (
            "IIIBBH" if self.bits == 32 else "IBBHQQ")
        self.sh_size = struct.calcsize(self.sh_fmt)
        self.sym_size = struct.calcsize(self.sym_fmt)
        self.shoff = shoff
        self.shentsize = shentsize
        if shnum or shstrndx == 0xffff:
            if shentsize < self.sh_size:
                raise ElfError(f"{path}: invalid section header size")
            if not shoff or shoff > size - self.sh_size:
                raise ElfError(f"{path}: invalid section header table")
        shnum = self.extended_count(shnum, 0, self.section_header, "sh_size")
        shstrndx = self.extended_count(shstrndx, 0xffff, self.section_header,
                                      "sh_link")
        if not shnum:
            raise ElfError(f"{path}: no section headers")
        for index in range(shnum):
            offset = shoff + index * shentsize
            if offset < 0 or offset + self.sh_size > size:
                raise ElfError(f"{path}: truncated section header table")
        self.sections = [self.section_header(index)
                         for index in range(shnum)]
        if shstrndx >= shnum:
            raise ElfError(f"{path}: invalid section name table index")
        shstr = self.section_data(self.sections[shstrndx], ".shstrtab")
        for section in self.sections:
            section.append(self.string(shstr, section[0], ".shstrtab"))
        self.check_names(shstr, (s[0] for s in self.sections), ".shstrtab")
        self.symtab = next((section for section in self.sections
                            if section[1] == 2), None)
        if self.symtab is None:
            raise ElfError(f"{path}: no symbol table")
        link = self.symtab[6]
        if link >= shnum:
            raise ElfError(f"{path}: invalid symbol string table index")
        self.strtab = self.sections[link]
        if self.strtab[1] != 3:
            raise ElfError(f"{path}: symbol string table is not a string table")
        if self.symtab[9] != self.sym_size:
            raise ElfError(f"{path}: invalid symbol table entry size")
        self.strings = self.section_data(self.strtab, ".strtab")
        self.symbols = self.section_data(self.symtab, ".symtab")
        if len(self.symbols) % self.sym_size:
            raise ElfError(f"{path}: truncated symbol table")
        offsets = (struct.unpack_from(self.endian + "I", self.symbols,
                                     offset)[0]
                   for offset in range(0, len(self.symbols), self.sym_size))
        self.check_names(self.strings, offsets, "symbol")

    def extended_count(self, count, sentinel, header, field):
        if count != sentinel:
            return count
        fields = ("sh_name", "sh_type", "sh_flags", "sh_addr", "sh_offset",
                  "sh_size", "sh_link", "sh_info", "sh_addralign",
                  "sh_entsize")
        return header(0)[fields.index(field)]

    def section_header(self, index):
        offset = self.shoff + index * self.shentsize
        return list(struct.unpack_from(self.sh_fmt, self.data, offset))

    def section_data(self, section, name):
        offset, size = section[4], section[5]
        if offset < 0 or size < 0 or offset > len(self.data) or \
                size > len(self.data) - offset:
            raise ElfError(f"{self.path}: {name} extends past end of file")
        return self.data[offset:offset + size]

    def string(self, strings, offset, name):
        if offset < 0 or offset >= len(strings):
            raise ElfError(f"{self.path}: invalid {name} string offset")
        end = strings.find(b"\0", offset)
        if end < 0:
            raise ElfError(f"{self.path}: unterminated {name} string")
        return strings[offset:end].decode("utf-8", "replace")

    def check_names(self, strings, offsets, name):
        if not strings.endswith(b"\0"):
            raise ElfError(f"{self.path}: unterminated {name} string table")
        if max(offsets, default=0) >= len(strings):
            raise ElfError(f"{self.path}: invalid {name} string offset")

    def section_size(self, name):
        for section in self.sections:
            if section[-1] == name:
                return section[5]
        return None

    def boundary_symbols(self):
        boundaries = {}
        for offset in range(0, len(self.symbols), self.sym_size):
            fields = struct.unpack_from(self.sym_fmt, self.symbols, offset)
            if self.bits == 32:
                name_offset, value, _, info, _, shndx = fields
            else:
                name_offset, info, _, shndx, value, _ = fields
            if shndx == 0 or info & 15 in (3, 4):
                continue
            name = self.string(self.strings, name_offset, "symbol")
            if name.endswith("_start") and \
                    (name not in boundaries or value < boundaries[name]):
                boundaries[name] = value
        return boundaries


def fail(message):
    print(f"symtab layout did not converge: {message}", file=sys.stderr)
    raise SystemExit(1)


def address(value):
    return f"0x{value:x}"


def main(argv):
    if len(argv) != 4:
        print("usage: check-symtab-layout.py THIN FINAL TABLE",
              file=sys.stderr)
        return 2
    thin_path, final_path, table_path = argv[1:]
    try:
        thin = Elf(thin_path)
        final = Elf(final_path)
    except (OSError, ElfError, struct.error) as error:
        fail(str(error))

    for name in (".setup.stack", ".setup.heap"):
        size = final.section_size(name)
        if size is None:
            fail(f"{name} missing from final image")
        if size == 0:
            fail(f"{name} empty in final image")

    try:
        thin_symbols = thin.boundary_symbols()
        final_symbols = final.boundary_symbols()
    except (ElfError, struct.error) as error:
        fail(str(error))
    if not thin_symbols:
        fail("first link contains no section boundaries")
    for name in sorted(thin_symbols):
        if name not in final_symbols:
            fail(f"{name} missing from final link")
        if thin_symbols[name] != final_symbols[name]:
            fail(f"{name} moved from {address(thin_symbols[name])} to "
                 f"{address(final_symbols[name])}")

    size = final.section_size(".symbols")
    if size is None:
        fail(".symbols missing from final image")
    try:
        table = Path(table_path)
        if not table.is_file():
            fail(f"{table_path}: not a regular file")
        table_size = len(table.read_bytes())
    except OSError as error:
        fail(str(error))
    if table_size != size:
        fail(f"table size {table_size} differs from section size {size}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

# SPDX-License-Identifier: LGPL-3.0-or-later
"""Bounded read-only native ARM64 diagnostics, with explicit physical RAM bounds."""
from enum import IntEnum
import re
import struct


class NativeMemoryError(RuntimeError):
    pass


class Descriptor(IntEnum):
    BLOCK = 1
    TABLE_OR_PAGE = 3


PHYSICAL_MASK = ((1 << 48) - 1) & -4096
READ_LIMIT = 256


class PhysicalRamReader:
    def __init__(self, execute, ranges):
        if not ranges or any(start < 0 or end <= start or end > 1 << 48 for start, end in ranges):
            raise NativeMemoryError('invalid explicit physical RAM bounds')
        self.execute, self.ranges = execute, tuple(ranges)

    def __call__(self, address, length):
        if not 0 < length <= READ_LIMIT or not any(start <= address and address + length <= end for start, end in self.ranges):
            raise NativeMemoryError('diagnostic read exceeds explicit physical RAM bounds')
        output = self.execute(f'monitor xp /{length}bx {address:#x}', to_string=True)
        data = bytearray()
        for line in output.splitlines():
            if not line.strip():
                continue
            match = re.fullmatch(r'\s*([0-9a-fA-F]+):((?:\s+0x[0-9a-fA-F]{2})+)\s*', line)
            if match is None or int(match[1], 16) != address + len(data):
                raise NativeMemoryError('invalid physical monitor memory response')
            data.extend(int(value, 16) for value in match[2].split())
        if len(data) != length:
            raise NativeMemoryError('physical monitor returned a different byte count')
        return bytes(data)


def lower_translation(read, ttbr, tcr, address):
    if address < 0 or address >= 1 << 64 or ttbr < 0 or ttbr >= 1 << 64 or tcr < 0 or tcr >= 1 << 64:
        raise NativeMemoryError('invalid native translation register or address')
    if tcr & (1 << 37):
        address &= (1 << 56) - 1
    bits = 64 - (tcr & 63)
    if (tcr >> 14) & 3 or tcr & (1 << 59) or ((tcr >> 32) & 7) > 5 or not 25 <= bits <= 48:
        raise NativeMemoryError('native diagnostic requires baseline 4KiB lower translation')
    first = 4 - (bits - 12 + 8) // 9
    root_bits = bits - 12 - 9 * (3 - first)
    alignment = 1 << (root_bits + 3)
    if tcr & (1 << 7) or address >= 1 << bits or ttbr & ((alignment - 1) & ~1):
        raise NativeMemoryError('disabled or invalid native lower translation')
    # TnSZ can shorten the initial table. Its base need only align to that
    # table's byte size; NT's paired 47-bit roots occupy 2KiB halves of a page.
    table = ttbr & ((1 << 48) - 1) & -alignment
    walk = []
    for level in range(first, 4):
        shift = 12 + 9 * (3 - level)
        slot = table + ((address >> shift) & 511) * 8
        data = read(slot, 8)
        if len(data) != 8:
            raise NativeMemoryError('short native table read')
        descriptor = struct.unpack('<Q', data)[0]
        walk.append({'level': level, 'slot': hex(slot), 'descriptor': hex(descriptor)})
        kind = descriptor & 3
        if kind == Descriptor.TABLE_OR_PAGE and level < 3:
            table = descriptor & PHYSICAL_MASK
            continue
        if (kind != Descriptor.BLOCK or level not in (1, 2)) and (kind != Descriptor.TABLE_OR_PAGE or level != 3):
            raise NativeMemoryError('invalid descriptor in native lower translation')
        physical = descriptor & PHYSICAL_MASK
        mask = (1 << shift) - 1
        if physical & mask:
            raise NativeMemoryError('unaligned native block descriptor')
        return {'physical': physical | (address & mask), 'remaining': (1 << shift) - (address & mask), 'walk': walk}
    raise NativeMemoryError('native translation did not reach a leaf')


def lower_memory(read, ttbr, tcr, address, length):
    if not 0 < length <= READ_LIMIT or address < 0 or address + length > 1 << 64:
        raise NativeMemoryError('invalid bounded native memory request')
    result, spans = bytearray(), []
    while len(result) < length:
        mapping = lower_translation(read, ttbr, tcr, address + len(result))
        count = min(length - len(result), mapping['remaining'])
        data = read(mapping['physical'], count)
        if len(data) != count:
            raise NativeMemoryError('short native physical memory read')
        result.extend(data)
        spans.append({'physical': hex(mapping['physical']), 'length': count, 'walk': mapping['walk']})
    return {'address': hex(address), 'bytes': result.hex(), 'spans': spans}


def stage1_memory(read, ttbr0, ttbr1, tcr, address, length):
    if address < 1 << 63:
        return lower_memory(read, ttbr0, tcr, address, length)
    if ((tcr >> 30) & 3) != 2 or tcr & (1 << 23) or tcr & (1 << 59):
        raise NativeMemoryError('native diagnostic requires baseline enabled 4KiB upper translation')
    bits = 64 - ((tcr >> 16) & 63)
    if not 25 <= bits <= 48 or address < (1 << 64) - (1 << bits) or address + length > 1 << 64:
        raise NativeMemoryError('noncanonical native upper diagnostic address')
    reduced = (tcr >> 16) & 63 | (tcr & (7 << 32))
    result = lower_memory(read, ttbr1, reduced, address & ((1 << bits) - 1), length)
    result['address'] = hex(address)
    return result


def stage1_read(read, ttbr0, ttbr1, tcr, address, length):
    """Read up to 4 KiB with the normal per-packet RAM and page checks."""
    if not 0 < length <= 4096 or address < 0 or address + length > 1 << 64:
        raise NativeMemoryError('invalid diagnostic span')
    return b''.join(
        bytes.fromhex(stage1_memory(read, ttbr0, ttbr1, tcr, address + start,
                                    min(READ_LIMIT, length - start))['bytes'])
        for start in range(0, length, READ_LIMIT)
    )

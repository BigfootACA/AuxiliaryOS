#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Generate an ELF function map or summarize an owned TCG profile."""
import argparse
import collections
from enum import IntEnum
import hashlib
import os
from pathlib import Path
import struct
import subprocess


class ElfMachine(IntEnum):
    AARCH64 = 183


class ElfProgramType(IntEnum):
    LOAD = 1


def function_map(args):
    with args.elf.open('rb') as source:
        header = source.read(64)
        if header[:6] != b'\x7fELF\x02\x01' or struct.unpack_from('<H', header, 18)[0] != ElfMachine.AARCH64:
            raise ValueError('expected a little-endian ARM64 ELF64 image')
        offset = struct.unpack_from('<Q', header, 32)[0]
        size, count = struct.unpack_from('<HH', header, 54)
        if size != 56 or not 0 < count <= 1024:
            raise ValueError('invalid ELF program header table')
        regions = []
        segments = []
        for index in range(count):
            source.seek(offset + index * size)
            kind, _, file_offset, virtual, _, file_size, memory_size, _ = struct.unpack('<IIQQQQQQ', source.read(size))
            if kind == ElfProgramType.LOAD:
                regions.append((virtual, virtual + memory_size))
                segments.append((virtual, file_offset, file_size))
        if not regions:
            raise ValueError('ELF has no loadable image')
        source.seek(0)
        digest = hashlib.file_digest(source, 'sha256').hexdigest()
    lower, upper = min(start for start, _ in regions), max(end for _, end in regions)
    environment = dict(os.environ, LC_ALL='C')
    symbols = subprocess.check_output(['readelf', '-WsW', str(args.elf)], text=True, env=environment)
    functions = {}
    markers = set()
    bounds = {'_hyp_text_start': set(), '_hyp_text_end': set()}
    for line in symbols.splitlines():
        fields = line.split()
        if len(fields) < 8 or not fields[0].removesuffix(':').isdigit() or fields[6] == 'UND':
            continue
        start, length, name = int(fields[1], 16), int(fields[2], 0), fields[7]
        if name in bounds:
            bounds[name].add(start)
        if fields[3] != 'FUNC':
            continue
        if not length or not lower <= start < start + length <= upper:
            continue
        if len(name) > 255 or any(character.isspace() for character in name):
            raise ValueError('function name cannot be represented in the profile map')
        previous = functions.get(start)
        candidate = (start + length, name)
        if previous is None or (candidate[0], -len(name), name) > (previous[0], -len(previous[1]), previous[1]):
            functions[start] = candidate
        if name == args.marker or name.startswith(args.marker + '.lto_priv.'):
            markers.add(start)
    if len(markers) != 1:
        raise ValueError('missing or ambiguous measurement marker')
    if any(len(value) != 1 for value in bounds.values()):
        raise ValueError('missing or ambiguous EL2 monitor text boundaries')
    hyp_start, hyp_end = (bounds[name].pop() for name in ('_hyp_text_start', '_hyp_text_end'))
    image_path = args.output.with_name(args.output.name + '.image')
    if args.output.exists() or image_path.exists():
        raise FileExistsError('profile map and image outputs must both be new')
    image = bytearray(upper - lower)
    with args.elf.open('rb') as source:
        for virtual, offset, length in segments:
            source.seek(offset)
            contents = source.read(length)
            if len(contents) != length:
                raise ValueError('truncated ELF load segment')
            image[virtual - lower:virtual - lower + length] = contents
    with image_path.open('xb') as output:
        output.write(image)
    with args.output.open('x') as output:
        output.write(f'elf {digest}\nkernel {lower:x} {upper:x} {args.physical_base:x}\nmarker {markers.pop():x}\n')
        output.write(f'hyp {hyp_start:x} {hyp_end:x}\n')
        for start, (end, name) in sorted(functions.items()):
            output.write(f'{start:x} {end:x} {name}\n')


def report(args):
    totals = collections.Counter()
    by_cpu = collections.Counter()
    metadata = {}
    for line in args.input.read_text().splitlines():
        if line.startswith('# '):
            key, value = line[2:].split('\t', 1)
            metadata[key] = value
        elif line and not line.startswith('cpu\t'):
            cpu, name, blocks, instructions = line.split('\t')
            totals[name] += int(instructions)
            by_cpu[int(cpu)] += int(instructions)
            if int(blocks) <= 0:
                raise ValueError('profile contains a nonpositive block count')
    if metadata.get('measured') != '1' or not totals:
        raise ValueError('the owned guest did not reach the measurement marker')
    total = sum(totals.values())
    print('ELF SHA256:', metadata['elf_sha256'])
    print('Unit:', metadata['unit'], '(not retired instructions or wall time)')
    print('CPU estimates:', dict(sorted(by_cpu.items())))
    for name, count in totals.most_common(args.limit):
        print(f'{count:14d} {100 * count / total:7.3f}% {name}')


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest='command', required=True)
    mapping = subparsers.add_parser('map', help='Map kernel virtual and physical code to ELF functions')
    mapping.add_argument('elf', type=Path)
    mapping.add_argument('output', type=Path, help='New map file; existing files are preserved')
    mapping.add_argument('--physical-base', type=lambda value: int(value, 0), required=True)
    mapping.add_argument('--marker', default='efi_el1_run')
    mapping.set_defaults(handler=function_map)
    summary = subparsers.add_parser('report', help='Summarize one QEMU PID profile after teardown')
    summary.add_argument('input', type=Path)
    summary.add_argument('--limit', type=int, default=30)
    summary.set_defaults(handler=report)
    args = parser.parse_args()
    args.handler(args)


if __name__ == '__main__':
    run()

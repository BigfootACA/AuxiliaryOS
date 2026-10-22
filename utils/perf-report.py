#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""
Report where a process spent its time, from what `perf record` wrote on the
target: each sample's address is found in the process's memory map, the file
behind it in the build tree (the unstripped binaries the image was made from)
and the function in that file's symbol table.

  utils/perf-report.py perf.data.txt [--build build] [--top 40] [--cross aarch64-linux-gnu-]
"""
import argparse
import bisect
import collections
import os
import subprocess
import sys


def parse(path):
    samples, maps, current, header = [], {}, None, ''
    with open(path, errors='replace') as data:
        for line in data:
            if line.startswith('# '):
                header = line[2:].strip()
            elif line.startswith('S '):
                fields = line.split()
                caller = int(fields[6], 16) if len(fields) > 6 else 0
                samples.append((int(fields[1], 16), int(fields[2]), fields[4], caller))
            elif line.startswith('M '):
                current = int(line.split()[1])
                maps[current] = []
            elif line.startswith('m ') and current is not None:
                fields = line[2:].split(None, 5)
                if len(fields) < 5:
                    continue
                start, end = (int(x, 16) for x in fields[0].split('-'))
                maps[current].append((start, end, fields[1], int(fields[2], 16), fields[5].strip() if len(fields) > 5 else ''))
    return header, samples, maps


def build_file(build, path):
    """The unstripped build output behind a path on the target, or None."""
    name = os.path.basename(path)
    candidates = []
    if name == 'ld.so':
        candidates.append(os.path.join(build, 'user', 'ldso.elf'))
    if name.endswith('.so'):
        candidates.append(os.path.join(build, 'user', name))
    candidates.append(os.path.join(build, 'user', name + '.elf'))
    for candidate in candidates:
        if os.path.exists(candidate):
            return candidate
    return None


class Symbols:
    """A file's functions by address, and its loadable segments to turn a file offset into one."""

    def __init__(self, path, cross):
        self.segments = []
        out = subprocess.run([cross + 'readelf', '-lW', path], capture_output=True, text=True).stdout
        for line in out.splitlines():
            fields = line.split()
            if fields and fields[0] == 'LOAD':
                self.segments.append((int(fields[1], 16), int(fields[2], 16), int(fields[4], 16)))
        out = subprocess.run([cross + 'nm', '-n', '--defined-only', path], capture_output=True, text=True).stdout
        self.addresses, self.names = [], []
        for line in out.splitlines():
            fields = line.split()
            if len(fields) == 3 and fields[1] in 'tTwW':
                self.addresses.append(int(fields[0], 16))
                self.names.append(fields[2])

    def address(self, offset):
        for file_offset, vaddr, size in self.segments:
            if file_offset <= offset < file_offset + size:
                return offset - file_offset + vaddr
        return offset

    def name(self, address):
        index = bisect.bisect_right(self.addresses, address) - 1
        return self.names[index] if index >= 0 else None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('data')
    parser.add_argument('--build', default='build')
    parser.add_argument('--top', type=int, default=40)
    parser.add_argument('--cross', default='aarch64-linux-gnu-')
    args = parser.parse_args()
    header, samples, maps = parse(args.data)
    if not samples:
        sys.exit('no samples in ' + args.data)
    symbols, functions, files, syscalls = {}, collections.Counter(), collections.Counter(), collections.Counter()
    callers = collections.defaultdict(collections.Counter)

    def resolve(ip, pid):
        """The file and function an address of pid lies in."""
        area = next((a for a in maps.get(pid, []) if a[0] <= ip < a[1]), None)
        if not area or not area[4]:
            return '[unknown]', '[unknown]'
        path = build_file(args.build, area[4])
        if not path:
            return area[4], '[no symbols]'
        if path not in symbols:
            symbols[path] = Symbols(path, args.cross)
        table = symbols[path]
        return area[4], table.name(table.address(ip - area[0] + area[3])) or hex(ip)

    for ip, pid, mode, caller in samples:
        if mode == 'k':
            files['[kernel]'] += 1
            functions[('[kernel]', '[kernel]')] += 1
            continue
        target, name = resolve(ip, pid)
        files[target] += 1
        functions[(target, name)] += 1
        if caller:
            # The link register names the caller only while the function is a leaf, as string routines are.
            callers[(target, name)][resolve(caller, pid)[1]] += 1
        # Time in the kernel is taken on the way back to the syscall stub, a leaf: its caller made the call.
        if name == 'syscall' and caller:
            syscalls[resolve(caller, pid)] += 1
    total = len(samples)
    print('# ' + header)
    print('# %d samples' % total)
    print('\n%8s  %s' % ('share', 'file'))
    for name, count in files.most_common():
        print('%7.2f%%  %s' % (100.0 * count / total, name))
    print('\n%8s  %-28s %s' % ('share', 'file', 'function'))
    for (target, name), count in functions.most_common(args.top):
        print('%7.2f%%  %-28s %s' % (100.0 * count / total, os.path.basename(target), name))
    if syscalls:
        print('\n%8s  %-28s %s' % ('share', 'file', 'calls into the kernel from'))
        for (target, name), count in syscalls.most_common(args.top):
            print('%7.2f%%  %-28s %s' % (100.0 * count / total, os.path.basename(target), name))
    print('\nCallers of the hottest functions, by the link register (exact for leaves only):')
    for (target, name), count in functions.most_common(8):
        if name == 'syscall' or not callers[(target, name)]:
            continue
        print('  %s (%.2f%%)' % (name, 100.0 * count / total))
        for caller, hits in callers[(target, name)].most_common(4):
            print('  %7.2f%%  <- %s' % (100.0 * hits / total, caller))


if __name__ == '__main__':
    main()

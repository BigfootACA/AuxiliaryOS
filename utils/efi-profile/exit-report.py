#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Validate actual native-monitor trap/full-exit counts, not cycle estimates."""
import argparse
from collections import Counter
import hashlib
from pathlib import Path
import subprocess


SYNC, IRQ, FIQ, SERROR = 0x2121, 0x2122, 0x2124, 0x2128
SYS64, SYS_RT = 0x18, 31 << 5


def parse_profile(text, digest):
    metadata, summaries, buckets, at_faults = {}, {}, {}, {}
    for line in text.splitlines():
        if line.startswith('# '):
            if '\t' in line:
                key, value = line[2:].split('\t', 1)
                if key in metadata:
                    raise ValueError('duplicate profile metadata')
                metadata[key] = value
            continue
        if not line:
            continue
        fields = line.split('\t')
        if fields[0] == 'S' and len(fields) == 7:
            cpu, *values = map(int, fields[1:])
            if cpu in summaries or cpu < 0 or any(value < 0 for value in values):
                raise ValueError('duplicate or invalid CPU summary')
            summaries[cpu] = tuple(values)
        elif fields[0] == 'B' and len(fields) == 7:
            cpu = int(fields[1])
            vector, esr, pc = (int(value, 0) for value in fields[2:5])
            traps, full = map(int, fields[5:])
            key = cpu, vector, esr, pc
            if key in buckets or cpu < 0 or vector not in (SYNC, IRQ, FIQ, SERROR):
                raise ValueError('duplicate or invalid exit bucket')
            if not 0 <= esr < 1 << 64 or not 0 <= pc < 1 << 64 or pc % 4 or traps <= 0 or not 0 <= full <= traps:
                raise ValueError('invalid syndrome, PC or exit counts')
            if (vector != SYNC and esr) or ((esr >> 26) & 63 == SYS64 and esr & SYS_RT):
                raise ValueError('stale asynchronous syndrome or unmasked SYS64 Rt')
            buckets[key] = traps, full
        elif fields[0] == 'A' and len(fields) == 7:
            cpu, stage = int(fields[1]), fields[2]
            fst, second, walk, count = map(int, fields[3:])
            key = cpu, stage, fst, second, walk
            if key in at_faults or cpu < 0 or stage not in ('S1', 'S12') or not 0 <= fst < 64:
                raise ValueError('duplicate or invalid AT fault bucket')
            if second not in (0, 1) or walk not in (0, 1) or (walk and not second) or count <= 0:
                raise ValueError('invalid AT S/PTW fields or fault count')
            at_faults[key] = count
        else:
            raise ValueError('malformed exit profile row')
    if metadata.get('format') not in ('arm64-exit-v1', 'arm64-exit-v2') or metadata.get('elf_sha256') != digest:
        raise ValueError('profile format or reference ELF does not match')
    if metadata['format'] == 'arm64-exit-v2':
        if metadata.get('at_fault_scope') != 'hardware AT results before client policy':
            raise ValueError('missing authenticated AT observation scope')
    elif at_faults:
        raise ValueError('legacy profile cannot contain AT fault observations')
    if metadata.get('scope') != 'authenticated native EL2 exits':
        raise ValueError('profile does not establish the native exit scope')
    for key in ('measured', 'stopped', 'invalid'):
        if metadata.get(key) not in ('0', '1'):
            raise ValueError('invalid observation window metadata')
    cpus = int(metadata['cpus'])
    if not 0 < cpus <= 256 or set(summaries) != set(range(cpus)):
        raise ValueError('missing or invalid CPU coverage')
    totals = Counter()
    for (cpu, _, _, _), (traps, full) in buckets.items():
        if cpu not in summaries:
            raise ValueError('bucket has no CPU summary')
        totals[cpu, 'traps'] += traps
        totals[cpu, 'full'] += full
    for cpu, (traps, full, trap_overflow, full_overflow, errors) in summaries.items():
        if full > traps or totals[cpu, 'traps'] + trap_overflow != traps or totals[cpu, 'full'] + full_overflow != full:
            raise ValueError('buckets do not account for the CPU totals')
        if full_overflow > trap_overflow or errors or trap_overflow or full_overflow:
            raise ValueError('read errors or bucket overflow: capture is incomplete')
    at_totals = Counter()
    for (cpu, _, _, _, _), count in at_faults.items():
        if cpu not in summaries:
            raise ValueError('AT fault has no CPU summary')
        at_totals[cpu] += count
    for cpu, faults in at_totals.items():
        attempts = sum(counts[0] for (owner, vector, esr, _), counts in buckets.items()
                       if owner == cpu and vector == SYNC and esr & ~(1 << 17) == 0x62111c10)
        if faults > attempts:
            raise ValueError('AT fault counts exceed actual AT instruction traps')
    if metadata['measured'] == '0':
        if buckets or at_faults or metadata['stopped'] != '0':
            raise ValueError('unmarked profile contains observations')
        return None
    if metadata['invalid'] != '0':
        raise ValueError('observer marked the capture invalid')
    if not buckets:
        raise ValueError('no native traps were measured')
    return metadata, summaries, buckets, at_faults


def operation(vector, esr):
    if vector != SYNC:
        return {IRQ: 'IRQ', FIQ: 'FIQ', SERROR: 'SError'}[vector]
    ec = (esr >> 26) & 63
    if ec == SYS64:
        op0, op1, crn, crm, op2 = (esr >> 20) & 3, (esr >> 14) & 7, (esr >> 10) & 15, (esr >> 1) & 15, (esr >> 17) & 7
        name = f'S{op0}_{op1}_C{crn}_C{crm}_{op2}'
        if op0 == 1:
            if not esr & 1 and (op1, crn, crm) == (4, 7, 8) and op2 in (0, 1):
                return 'AT S1E2W' if op2 else 'AT S1E2R'
            return ('SYSL ' if esr & 1 else 'SYS ') + name
        known = {
            (3, 4, 4, 1, 0): 'SP_EL1', (3, 4, 1, 0, 0): 'SCTLR_EL2', (3, 4, 12, 0, 0): 'VBAR_EL2',
            (3, 4, 13, 0, 2): 'TPIDR_EL2', (3, 4, 2, 0, 0): 'TTBR0_EL2', (3, 4, 2, 0, 2): 'TCR_EL2',
        }
        return ('MRS ' if esr & 1 else 'MSR ') + known.get((op0, op1, crn, crm, op2), name)
    return {1: 'WFI/WFE', 0x16: 'HVC', 0x17: 'SMC', 0x1a: 'ERET', 0x20: 'instruction abort', 0x24: 'data abort'}.get(ec, f'EC=0x{ec:x}')


def fixture_addresses(elf):
    symbols = {}
    for line in subprocess.check_output(['readelf', '-WsW', str(elf)], text=True).splitlines():
        fields = line.split()
        if len(fields) >= 8 and fields[7].startswith('native_nv_') and fields[6] != 'UND':
            if fields[7] in symbols and symbols[fields[7]] != int(fields[1], 16):
                raise ValueError('ambiguous calibration fixture symbol')
            symbols[fields[7]] = int(fields[1], 16)
    base = symbols['native_nv_register_start']
    return {name: 0x18000000 + address - base for name, address in symbols.items()}


def calibrate(profile, addresses):
    metadata, _, buckets, at_faults = profile
    if metadata['stopped'] != '0':
        raise ValueError('calibration must not include a physical handoff')
    expected = {
        'native_nv_read_tpidr_x0': (1, 0, (3, 4, 13, 0, 2, 1)),
        'native_nv_read_tpidr_xzr': (1, 0, (3, 4, 13, 0, 2, 1)),
        'native_nv_write_lower_vbar': (2, 2, (3, 0, 12, 0, 0, 0)),
        'native_nv_read_lower_vbar': (2, 2, (3, 0, 12, 0, 0, 1)),
        'native_nv_write_lower_sctlr': (1, 1, (3, 0, 1, 0, 0, 0)),
    }
    for name, (traps, full, fields) in expected.items():
        pc = addresses[name]
        op0, op1, crn, crm, op2, read = fields
        esr = (SYS64 << 26) | (1 << 25) | (op0 << 20) | (op1 << 14) | (crn << 10) | (crm << 1) | (op2 << 17) | read
        rows = [(key, counts) for key, counts in buckets.items() if key[1] == SYNC and key[3] == pc]
        if len(rows) != 1 or rows[0][0][2] != esr or rows[0][1] != (traps, full):
            raise ValueError('wrong actual trap/full-exit count or syndrome: ' + name)
    expected_faults = {
        (0, 'S1', 15, 0, 0): 1, (0, 'S1', 11, 0, 0): 1, (0, 'S1', 7, 0, 0): 1,
        (0, 'S1', 7, 1, 1): 1, (0, 'S12', 15, 1, 0): 1, (0, 'S12', 7, 1, 0): 1,
    }
    if metadata['format'] != 'arm64-exit-v2' or at_faults != expected_faults:
        raise ValueError('wrong actual S1/S2 final/table-walk AT fault classification')
    print('CALIBRATION PASS: TPIDR reads1/0 each; lower VBAR write2/2, VBAR read2/2, SCTLR write1/1 (traps/full exits)')
    print('AT CALIBRATION PASS: three local S1 faults, one S2 table-walk fault and two final S12 faults')


def report(profile, limit):
    metadata, summaries, buckets, at_faults = profile
    traps = sum(row[0] for row in summaries.values())
    full = sum(row[1] for row in summaries.values())
    print(f'Unit: actual native EL2 traps/full exits; {traps} traps, {full} full exits; not wall time or cycles')
    print('Window ended at handoff:', metadata['stopped'])
    operations, sites = {}, {}
    for (_, vector, esr, pc), values in buckets.items():
        name = operation(vector, esr)
        for table, key in ((operations, name), (sites, (pc, name))):
            previous = table.get(key, (0, 0))
            table[key] = tuple(a + b for a, b in zip(previous, values))
    print('operation\ttraps\tfull_exits\tshare_of_full_exits')
    for name, (count, exits) in sorted(operations.items(), key=lambda row: (-row[1][1], row[0]))[:limit]:
        print(f'{name}\t{count}\t{exits}\t{100 * exits / max(full, 1):.3f}%')
    for (pc, name), (count, exits) in sorted(sites.items(), key=lambda row: (-row[1][1], row[0]))[:limit]:
        print(f'site\t0x{pc:x}\t{name}\t{count}\t{exits}')
    faults = Counter()
    for (_, stage, fst, second, walk), count in at_faults.items():
        faults[stage, fst, second, walk] += count
    if metadata['format'] == 'arm64-exit-v2':
        print('AT faults: actual hardware results before client policy; distinct from full-exit counts')
        for (stage, fst, second, walk), count in faults.most_common():
            print(f'AT_FAULT\t{stage}\tFST=0x{fst:x}\tS={second}\tPTW={walk}\t{count}')


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path, help='One owned observer output directory')
    parser.add_argument('--elf', type=Path, required=True)
    parser.add_argument('--calibrate', action='store_true')
    parser.add_argument('--limit', type=int, default=20)
    args = parser.parse_args()
    if args.limit <= 0:
        parser.error('limit must be positive')
    with args.elf.open('rb') as source:
        digest = hashlib.file_digest(source, 'sha256').hexdigest()
    captures = []
    for path in sorted(args.directory.glob('*.tsv')):
        profile = parse_profile(path.read_text(), digest)
        if profile is None:
            print('Excluded unmarked preflight:', path.name)
        else:
            captures.append((path, profile))
    if len(captures) != 1:
        raise ValueError('expected exactly one marked capture')
    path, profile = captures[0]
    print('Capture:', path.name)
    if args.calibrate:
        calibrate(profile, fixture_addresses(args.elf))
    report(profile, args.limit)


if __name__ == '__main__':
    try:
        run()
    except (OSError, ValueError, KeyError, IndexError, subprocess.CalledProcessError) as error:
        raise SystemExit('FAIL: ' + str(error)) from error

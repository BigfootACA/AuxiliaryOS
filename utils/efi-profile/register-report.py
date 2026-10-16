#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Validate MMU register observations, summarize operands or check calibration."""
import argparse
from collections import Counter
import hashlib
from pathlib import Path


REGISTERS = {"SCTLR_EL1", "TCR_EL1", "TTBR0_EL1", "TTBR1_EL1", "MAIR_EL1"}
OPERATIONS = REGISTERS | {
    "DC_IVAC", "DC_CVAC", "DC_CVAU", "DC_CIVAC", "DC_ISW", "DC_CSW", "DC_CISW", "DC_ZVA", "DC_CVAP", "DC_CVADP",
    "IC_IVAU", "IC_IALLU", "IC_IALLUIS", "TLBI_VMALLE1IS", "TLBI_VMALLE1", "TLBI_VAE1IS", "TLBI_VAE1", "TLBI_ASIDE1IS",
    "TLBI_ASIDE1", "TLBI_VAAE1IS", "TLBI_VAAE1", "TLBI_VALE1IS", "TLBI_VALE1", "TLBI_VAALE1IS", "TLBI_VAALE1",
}
SCTLR_CACHED_MASK = (1 << 0) | (1 << 2) | (1 << 12)  # M, C, I


def read_profile(path, digest):
    metadata, summaries, available, operands, sites = {}, {}, {}, {}, []
    for line in path.read_text().splitlines():
        if line.startswith("# "):
            if "\t" in line:
                name, value = line[2:].split("\t", 1)
                if name in metadata:
                    raise ValueError("duplicate profile metadata")
                metadata[name] = value
            continue
        if not line:
            continue
        fields = line.split("\t")
        kind = fields[0]
        if kind in ("S", "A", "V"):
            cpu, register = int(fields[1]), fields[2]
            if cpu < 0 or register not in OPERATIONS:
                raise ValueError("invalid CPU or register")
            key = (cpu, register)
        if kind == "S" and len(fields) == 10:
            values = tuple(map(int, fields[3:]))
            if key in summaries or any(value < 0 for value in values):
                raise ValueError("duplicate or invalid register summary")
            summaries[key] = values
        elif kind == "A" and len(fields) == 4:
            if key in available or fields[3] not in ("0", "1"):
                raise ValueError("duplicate or invalid register exposure")
            available[key] = fields[3] == "1"
        elif kind == "V" and len(fields) == 5:
            value, count = int(fields[3], 0), int(fields[4])
            entry = (key, value)
            if entry in operands or not 0 <= value < 1 << 64 or count <= 0:
                raise ValueError("duplicate or invalid operand bucket")
            operands[entry] = count
        elif kind == "I" and len(fields) == 6:
            pc, register, source, opcode, count = int(fields[1], 0), fields[2], int(fields[3]), int(fields[4], 0), int(fields[5])
            if pc < 0 or register not in OPERATIONS or not 0 <= source <= 31 or not 0 <= opcode < 1 << 32 or count <= 0:
                raise ValueError("invalid executed instruction site")
            sites.append((pc, register, source, opcode, count))
        else:
            raise ValueError("unknown or malformed observer row")
    if metadata.get("format") != "arm64-mmu-v1" or metadata.get("elf_sha256") != digest:
        raise ValueError("profile format or reference ELF does not match")
    if metadata.get("scope") != "non-kernel EL1":
        raise ValueError("profile does not establish the observed execution level")
    if metadata.get("measured") not in ("0", "1") or metadata.get("stopped") not in ("0", "1"):
        raise ValueError("invalid observation window metadata")
    if set(summaries) != set(available) or any(key not in summaries for key, _ in operands):
        raise ValueError("operand or architectural coverage lacks a summary")
    histogram = Counter()
    for (key, _), count in operands.items():
        histogram[key] += count
    totals = Counter()
    for key, row in summaries.items():
        count, previous, errors, overflow, reads, equal, architectural_errors = row
        if previous > max(0, count - 1) or equal > reads or reads + architectural_errors > count - errors:
            raise ValueError("inconsistent repeated/architectural observations")
        if histogram[key] + overflow != count - errors:
            raise ValueError("operand histogram does not account for attempts")
        if available[key] and reads + architectural_errors != count - errors:
            raise ValueError("exposed register was not observed for each readable operand")
        if not available[key] and (reads or equal or architectural_errors):
            raise ValueError("unexposed architectural register has observations")
        if errors or architectural_errors:
            raise ValueError("register reads failed; observation is incomplete")
        totals[key[1]] += count
    instruction_totals = Counter()
    for _, register, _, _, count in sites:
        instruction_totals[register] += count
    if any(instruction_totals[name] != totals[name] for name in OPERATIONS):
        raise ValueError("executed site totals differ from register attempts")
    if metadata["measured"] == "0":
        if sum(totals.values()):
            raise ValueError("unmarked profile contains measured attempts")
        return None
    if metadata.get("invalid") != "0":
        raise ValueError("observer marked the capture invalid")
    return summaries, available, operands, sites, metadata


def calibrate(profile):
    summaries, available, operands, sites, metadata = profile
    if set(summaries) != {(0, name) for name in OPERATIONS} or metadata["stopped"] != "0":
        raise ValueError("calibration requires the single-CPU benchmark without handoff")
    for name in OPERATIONS:
        expected = {"SCTLR_EL1": 129, "TTBR1_EL1": 1, "DC_CVAU": 129, "DC_CVAC": 129}.get(name, 0)
        previous = 128 if name in ("SCTLR_EL1", "DC_CVAU", "DC_CVAC") else 0
        reads = expected if name in REGISTERS else 0
        if available[0, name] != (name in REGISTERS) or summaries[0, name] != (expected, previous, 0, 0, reads, reads, 0):
            raise ValueError("incorrect calibration count/operand/architectural equality for " + name)
    control = [(value, count) for ((_, name), value), count in operands.items() if name == "SCTLR_EL1"]
    if len(control) != 1 or control[0][1] != 129 or control[0][0] & SCTLR_CACHED_MASK != SCTLR_CACHED_MASK:
        raise ValueError("calibration did not observe the cached firmware control value")
    if operands.get(((0, "TTBR1_EL1"), 0)) != 1:
        raise ValueError("calibration did not observe the zero register operand")
    if any(source != 31 for _, name, source, _, _ in sites if name == "TTBR1_EL1"):
        raise ValueError("inactive upper-root test did not execute with XZR")
    for operation in ("DC_CVAU", "DC_CVAC"):
        addresses = [(value, count) for ((_, name), value), count in operands.items() if name == operation]
        if len(addresses) != 1 or addresses[0][1] != 129 or not addresses[0][0] or addresses[0][0] % 16:
            raise ValueError("cache calibration did not observe the known aligned buffer: " + operation)
    print("CALIBRATION PASS: SCTLR129, TTBR1/XZR1, DC_CVAU129, DC_CVAC129, no counted MRS or other operations")


def report(profile):
    summaries, _, operands, sites, metadata = profile
    print("Unit: attempted non-kernel EL1 MMU operations; operand equality does not prove that an operation can be skipped")
    print("Window ended at handoff:", metadata["stopped"])
    print("operation\tattempts\tsame_previous\tarch_reads\toperand_equals_register\tuntracked_attempts")
    for name in sorted(OPERATIONS):
        rows = [row for (_, register), row in summaries.items() if register == name]
        total = tuple(map(sum, zip(*rows))) if rows else (0,) * 7
        if not total[0] and name not in REGISTERS:
            continue
        print(name, total[0], total[1], total[4], total[5], total[3], sep="\t")
        values = Counter()
        for ((_, register), value), count in operands.items():
            if register == name:
                values[value] += count
        for value, count in values.most_common(8):
            print(f"  operand=0x{value:x}\tattempts={count}")
    pc_counts = Counter()
    for pc, name, _, _, count in sites:
        pc_counts[pc, name] += count
    for (pc, name), count in pc_counts.most_common(12):
        print(f"site\t0x{pc:x}\t{name}\t{count}")


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="One owned observer output directory")
    parser.add_argument("--elf", type=Path, required=True, help="Matching reference kernel ELF")
    parser.add_argument("--calibrate", action="store_true", help="Require exact benchmark counts, values and coverage")
    args = parser.parse_args()
    with args.elf.open("rb") as source:
        digest = hashlib.file_digest(source, "sha256").hexdigest()
    captures = []
    for path in sorted(args.directory.glob("*.tsv")):
        profile = read_profile(path, digest)
        if profile is None:
            print("Excluded unmarked preflight:", path.name)
        else:
            captures.append((path, profile))
    if len(captures) != 1:
        raise ValueError("expected exactly one marked capture")
    path, profile = captures[0]
    print("Capture:", path.name)
    if args.calibrate:
        calibrate(profile)
    report(profile)


if __name__ == "__main__":
    try:
        run()
    except (OSError, ValueError, IndexError) as error:
        raise SystemExit("FAIL: " + str(error)) from error

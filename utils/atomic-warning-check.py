#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check diagnostics emitted by explicit atomic-sleep negative controls."""

import re
import sys

WARNING = "WARNING: Unexpected kernel behavior: might_sleep called from atomic context"
TIMESTAMP = re.compile(r"^\[\s*\d+(?:\.\d+)?\]\s*")


def warning_blocks(lines):
    blocks = []
    for index, line in enumerate(lines):
        if WARNING not in line:
            continue
        end = index + 1
        while end < len(lines) and lines[end].startswith("EMERG: "):
            end += 1
        blocks.append((index, "\n".join(lines[index:end])))
    return blocks


def validate(log, debug_enabled):
    lines = [TIMESTAMP.sub("", line) for line in log.splitlines()]
    blocks = warning_blocks(lines)
    matched = set()

    def probes(markers, summary, expected_summary, sources):
        positions = [[index for index, line in enumerate(lines) if marker in line]
                     for marker in markers]
        endings = [index for index, line in enumerate(lines) if summary in line]
        if not any(positions) and not endings:
            return True
        if any(len(position) != 1 for position in positions) or len(endings) != 1:
            return False
        ending = endings[0]
        if expected_summary not in lines[ending]:
            return False
        starts = [position[0] for position in positions] + [ending]
        if any(start >= end for start, end in zip(starts, starts[1:])):
            return False
        for start, end, source in zip(starts, starts[1:], sources):
            located = [(index, block) for index, (line, block) in enumerate(blocks)
                       if start < line < end]
            expected = int(debug_enabled and source is not None)
            if len(located) != expected:
                return False
            if expected and not re.search(
                    r"(?m)^EMERG:\s+#\d+\s+.*\b" + re.escape(source)
                    + r"(?:[.$][\w.$]+)?\+0x[0-9a-fA-F]+\b", located[0][1]):
                return False
            matched.update(index for index, _ in located)
        return True

    if not probes([
        "atomic sleep probe: initial-normal",
        "atomic sleep probe: spinlock",
        "atomic sleep probe: user-frame-spinlock",
        "atomic sleep probe: irq-save",
        "atomic sleep probe: zero-timeout-mutex",
        "atomic sleep probe: final-normal",
    ], "atomic sleep self test done:",
            "atomic sleep self test done: 8 passed, 0 failed", [
                None, "atomic_sleep_selftest_run", "atomic_sleep_selftest_run",
                "atomic_sleep_selftest_run", "atomic_sleep_mutex_probe", None,
            ]):
        return None
    if not probes([
        "file fault sleep probe: locked",
        "file fault sleep probe: unlocked",
    ], "real user file fault sleep/handoff/resumption verified",
            "real user file fault sleep/handoff/resumption verified", [
                "test_user_fault_sleep_context", None,
            ]):
        return None
    return len(blocks) if len(matched) == len(blocks) else None


def self_test():
    def block(symbol):
        return (f"ALERT: {WARNING}\nEMERG: Stack backtrace:\n"
                f"EMERG:   #0 0xffff000001000000 kernel+0x100000 {symbol}+0x10\n")

    atomic = ("atomic sleep probe: initial-normal\n"
              "atomic sleep probe: spinlock\n" + block("atomic_sleep_selftest_run") +
              "atomic sleep probe: user-frame-spinlock\n" + block("atomic_sleep_selftest_run") +
              "atomic sleep probe: irq-save\n" + block("atomic_sleep_selftest_run") +
              "atomic sleep probe: zero-timeout-mutex\n" + block("atomic_sleep_mutex_probe") +
              "atomic sleep probe: final-normal\n"
              "atomic sleep self test done: 8 passed, 0 failed\n")
    fault = ("file fault sleep probe: locked\n" + block("test_user_fault_sleep_context") +
             "file fault sleep probe: unlocked\n"
             "mm-test: real user file fault sleep/handoff/resumption verified on arm64\n")
    good = atomic + fault
    disabled = good
    for symbol in ("atomic_sleep_selftest_run", "atomic_sleep_mutex_probe",
                   "test_user_fault_sleep_context"):
        disabled = disabled.replace(block(symbol), "")
    cases = [
        (validate(good, True) == 5, "explicit negative controls pass"),
        (validate("", True) == 0, "a selected group need not run negative controls"),
        (validate("INFO: EFI network self test done: 82 passed, 0 failed\n", True) == 0,
         "a quiet EFI network group passes"),
        (validate(atomic, True) == 4, "atomic controls can run alone"),
        (validate(fault, True) == 1, "fault controls can run alone"),
        (validate(disabled, False) == 0, "disabled controls require no warnings"),
        (validate(good, False) is None, "disabled controls reject warnings"),
        (validate("\n".join("[    1.234567]  " + line for line in good.splitlines()), True) == 5,
         "raw timestamped serial stacks are parsed"),
        (validate(good.replace("test_user_fault_sleep_context+", "test_user_fault_sleep_context.lto_priv.0+"), True) == 5,
         "LTO stack suffixes retain the source identity"),
        (validate(good.replace(block("test_user_fault_sleep_context"), ""), True) is None,
         "a missing negative-control warning fails"),
        (validate(good + block("unrelated_helper"), True) is None,
         "an extra warning fails"),
        (validate(good.replace(block("atomic_sleep_selftest_run"), block("unrelated_bug"), 1), True) is None,
         "a different source cannot replace a deliberate warning"),
        (validate(good.replace(block("test_user_fault_sleep_context"),
                               block("unrelated_bug") + "INFO: test_user_fault_sleep_context+0x10\n"), True) is None,
         "follow-on text cannot stand in for a stack frame"),
        (validate(good.replace("atomic sleep probe: initial-normal\n",
                               "atomic sleep probe: initial-normal\n" + block("atomic_sleep_selftest_run"), 1)
                  .replace("atomic sleep probe: spinlock\n" + block("atomic_sleep_selftest_run"),
                           "atomic sleep probe: spinlock\n", 1), True) is None,
         "a correct source outside its negative-control interval fails"),
        (validate(good.replace("atomic sleep probe: irq-save\n", ""), True) is None,
         "an incomplete probe sequence fails"),
        (validate(good + "atomic sleep probe: irq-save\n", True) is None,
         "duplicate probe markers fail"),
        (validate(good.replace("8 passed, 0 failed", "7 passed, 1 failed"), True) is None,
         "failed controls cannot authorize warnings"),
        (validate(good + block("sysfs_attribute_publish") +
                  "sysfs attribute self test done: 78 passed, 0 failed\n", True) is None,
         "a successful sysfs test cannot authorize sleeping under a spinlock"),
        (validate(good + block("metadata_selftest") + block("efi_domain_free_pages") +
                  "EFI address metadata self test done: 20 passed, 0 failed\n", True) is None,
         "a successful EFI test cannot authorize sleeping with IRQs masked"),
        (validate(good + block("mm_self_test") +
                  "mm-test: the memory tester rejects a corrupted word\n", True) is None,
         "a memory-test success cannot authorize an unrelated warning"),
    ]
    failed = 0
    for passed, description in cases:
        print(f"{'PASS' if passed else 'FAIL'}: {description}")
        failed += not passed
    print(f"atomic warning matcher: {len(cases) - failed} passed, {failed} failed")
    return int(bool(failed))


def main():
    if len(sys.argv) == 2 and sys.argv[1] == "--self-test":
        return self_test()
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} LOG DEBUG_ATOMIC_SLEEP(y|n)", file=sys.stderr)
        return 2
    with open(sys.argv[1], encoding="utf-8", errors="replace") as source:
        expected = validate(source.read(), sys.argv[2] == "y")
    if expected is None:
        print("atomic warning check: missing probe or unexpected warning source", file=sys.stderr)
        return 1
    print(expected)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

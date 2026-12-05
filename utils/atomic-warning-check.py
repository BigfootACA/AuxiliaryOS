#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check diagnostics emitted by explicit atomic-sleep negative controls."""

import re
import sys

WARNING = "WARNING: Unexpected kernel behavior: might_sleep called from atomic context"
TIMESTAMP = re.compile(r"^\[\s*\d+(?:\.\d+)?\]\s*")
FRAME = re.compile(
    r"(?m)^EMERG:\s+#\d+\s+.*\s+(?P<symbol>[A-Za-z_]\w*(?:[.$]\w+)*)"
    r"\+0x[0-9a-fA-F]+\b"
)
CLONE_SUFFIX = re.compile(
    r"\.(?:lto_priv|isra|constprop|part)\.\d+$|\.cold$"
)


def clone_base(symbol):
    return CLONE_SUFFIX.sub("", symbol)


def frame_source(block):
    for match in FRAME.finditer(block):
        yield clone_base(match.group("symbol"))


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
    sources = {
        "atomic_sleep_mutex_probe": 0,
        "atomic_sleep_selftest_run": 0,
        "test_user_fault_sleep_context": 0,
    }
    aliases = {
        "atomic_sleep_mutex_probe": {"atomic_sleep_mutex_probe"},
        "atomic_sleep_selftest_run": {"atomic_sleep_selftest_run", "selftest_run_one"},
        "test_user_fault_sleep_context": {"test_user_fault_sleep_context", "mm_self_test"},
    }

    def summary(prefix, expected):
        entries = [(index, line) for index, line in enumerate(lines) if prefix in line]
        if not entries:
            return None
        if len(entries) != 1 or expected not in entries[0][1]:
            return -1
        return entries[0][0]

    atomic_end = summary(
        "atomic sleep self test done:", "atomic sleep self test done: 8 passed, 0 failed"
    )
    if atomic_end == -1:
        return None
    fault_end = summary(
        "real user file fault sleep/handoff/resumption verified",
        "real user file fault sleep/handoff/resumption verified",
    )
    if fault_end == -1:
        return None

    if debug_enabled:
        if atomic_end is not None:
            sources["atomic_sleep_selftest_run"] = 3
            sources["atomic_sleep_mutex_probe"] = 1
        if fault_end is not None:
            sources["test_user_fault_sleep_context"] = 1

    found = {source: [] for source in sources}
    for index, (line, block) in enumerate(blocks):
        source = next((name for symbol in frame_source(block)
                       for name, candidates in aliases.items()
                       if symbol in candidates), None)
        if source is None:
            return None
        found[source].append((index, line))

    for source, expected in sources.items():
        if len(found[source]) != expected:
            return None
        end = atomic_end if source.startswith("atomic_sleep_") else fault_end
        if found[source] and (end is None or any(line >= end for _, line in found[source])):
            return None
    return len(blocks)


def self_test():
    def block(symbol):
        return (f"ALERT: {WARNING}\nEMERG: Stack backtrace:\n"
                f"EMERG:   #0 0xffff000001000000 kernel+0x100000 {symbol}+0x10\n")

    atomic = (block("atomic_sleep_selftest_run") * 3 +
              "ALERT: " + WARNING + "\nEMERG: Stack backtrace:\n"
              "EMERG:   #0 0xffff000001000000 kernel+0x100000 mutex_lock_uninterruptible+0x10\n"
              "EMERG:   #1 0xffff000001000000 kernel+0x100000 atomic_sleep_mutex_probe+0x10\n"
              "EMERG:   #2 0xffff000001000000 kernel+0x100000 atomic_sleep_selftest_run+0x10\n"
              "atomic sleep self test done: 8 passed, 0 failed\n")
    fault = (block("test_user_fault_sleep_context") +
             "mm-test: real user file fault sleep/handoff/resumption verified on arm64\n")
    clone_good = (
        block("atomic_sleep_selftest_run.lto_priv.0") +
        block("selftest_run_one.isra.1") +
        block("atomic_sleep_selftest_run.constprop.2") +
        block("atomic_sleep_mutex_probe.part.3") +
        "atomic sleep self test done: 8 passed, 0 failed\n"+
        block("mm_self_test.cold") +
        "mm-test: real user file fault sleep/handoff/resumption verified on arm64\n"
    )
    no_number = (
        ("atomic_sleep_selftest_run.lto_priv.0", "atomic_sleep_selftest_run.lto_priv"),
        ("selftest_run_one.isra.1", "selftest_run_one.isra"),
        ("atomic_sleep_selftest_run.constprop.2", "atomic_sleep_selftest_run.constprop"),
        ("atomic_sleep_mutex_probe.part.3", "atomic_sleep_mutex_probe.part"),
    )
    good = atomic + fault
    disabled = ("atomic sleep self test done: 8 passed, 0 failed\n"
                "mm-test: real user file fault sleep/handoff/resumption verified on arm64\n")
    cases = [
        (validate(good, True) == 5, "explicit negative controls pass"),
        (validate("", True) == 0, "a selected group need not run negative controls"),
        (validate("INFO: EFI network self test done: 82 passed, 0 failed\n", True) == 0,
         "a quiet EFI network group passes"),
        (validate(atomic, True) == 4, "mutex probe is counted separately from its caller"),
        (validate(fault, True) == 1, "fault controls can run alone"),
        (validate(disabled, False) == 0, "disabled controls require no warnings"),
        (validate(good, False) is None, "disabled controls reject warnings"),
        (validate("\n".join("[    1.234567]  " + line for line in good.splitlines()), True) == 5,
         "raw timestamped serial stacks are parsed"),
        (validate(good.replace("test_user_fault_sleep_context+", "test_user_fault_sleep_context.lto_priv.0+"), True) == 5,
         "LTO stack suffixes retain the source identity"),
        (validate(clone_good, True) == 5,
         "all GCC LTO and IPA clone suffixes retain the source identity"),
        (validate(clone_good.replace(
            "mm_self_test.cold+0x10\n",
            "mm_self_test.lto_priv.0+0x10\n"
        ), True) == 5,
         "a cloned memory-test frame beats its selftest caller"),
        *[(validate(clone_good.replace(old, new), True) is None,
           f"a clone suffix without its number is rejected: {new}")
          for old, new in no_number],
        (validate(clone_good.replace(
            "mm_self_test.cold+0x10\n",
            "mm_self_test_extra.cold+0x10\n"
        ), True) is None,
         "a clone suffix cannot match a longer symbol prefix"),
        (validate(good.replace(
            "atomic_sleep_selftest_run+0x10\n",
            "atomic_sleep_selftest_run_helper+0x10\n"
        ), True) is None,
         "a clone matcher cannot accept an atomic helper prefix"),
        (validate(good.replace(block("test_user_fault_sleep_context"), ""), True) is None,
         "a missing negative-control warning fails"),
        (validate(good + block("unrelated_helper"), True) is None,
         "an extra warning fails"),
        (validate(good.replace(block("atomic_sleep_selftest_run"), block("unrelated_bug"), 1), True) is None,
         "a different source cannot replace a deliberate warning"),
        (validate(good.replace(block("test_user_fault_sleep_context"),
                               block("unrelated_bug") + "INFO: test_user_fault_sleep_context+0x10\n"), True) is None,
         "follow-on text cannot stand in for a stack frame"),
        (validate(good.replace("atomic sleep self test done: 8 passed, 0 failed\n", ""), True) is None,
         "atomic warnings require the successful control summary"),
        (validate(good + "atomic sleep self test done: 8 passed, 0 failed\n", True) is None,
         "duplicate atomic control summaries fail"),
        (validate(good.replace(block("atomic_sleep_selftest_run") * 3,
                               block("atomic_sleep_selftest_run") * 2), True) is None,
         "each counted atomic control must emit its expected warning"),
        (validate(good.replace(block("test_user_fault_sleep_context") +
                               "mm-test: real user file fault sleep/handoff/resumption verified on arm64\n",
                               "mm-test: real user file fault sleep/handoff/resumption verified on arm64\n" +
                               block("test_user_fault_sleep_context")), True) is None,
         "fault warnings after the success summary are rejected"),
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

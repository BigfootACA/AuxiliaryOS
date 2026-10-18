#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Measure real EFI memory operations and require successful image completion."""

import argparse
import os
import re
import selectors
import signal
import subprocess
import time


def counter_result(output, label):
    pattern = (
        rb"(?:^|\n)" + re.escape(label) + rb" ticks=0x([0-9a-fA-F]{16})"
        rb" frequency=0x([0-9a-fA-F]{16})\r?\n"
    )
    match = re.search(pattern, output)
    if match is None:
        return None
    return tuple(int(value, 16) for value in match.groups())


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True)
    parser.add_argument("--kind", choices=("upper-memory", "firmware-walk", "upper-tlbi", "upper-index", "lower-index", "upper-sparse"), default="upper-memory")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    firmware = args.kind == "firmware-walk"
    fixture, label, expected, description = {
        "upper-memory": ("UpperMemoryBench", b"EFI_UPPER_BENCH", b" stores=4096 vmas=512", "4096 upper ST1 stores, 512 extra VMAs"),
        "firmware-walk": ("FirmwareWalkBench", b"EFI_FIRMWARE_WALK_BENCH", b" queries=8192 pages=512", "8192 firmware AT queries, 512 pages"),
        "upper-tlbi": ("UpperTlbiBench", b"EFI_UPPER_TLBI_BENCH", b" rounds=16 pages=128", "16 actual TLBI rounds over 128 upper pages"),
        "upper-index": ("UpperIndexBench", b"EFI_UPPER_INDEX_BENCH", b" pages=4096 rounds=2", "4096 upper data/code aliases with TLBI and reverse remapping"),
        "lower-index": ("LowerIndexBench", b"EFI_LOWER_INDEX_BENCH", b" pages=8192 rounds=3", "8192 lower data/code aliases, forward/reverse/permuted faults"),
        "upper-sparse": ("UpperSparseBench", b"EFI_UPPER_EMPTY_BENCH", b" rounds=256 branches=512", "256 empty TLBIs over 512 retained upper branches"),
    }[args.kind]
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    output = bytearray()
    phase = "login"
    deadline = time.monotonic() + 120

    def send(text):
        process.stdin.write(text.encode())
        process.stdin.flush()

    try:
        with open(args.log, "wb", buffering=0) as log:
            while time.monotonic() < deadline:
                for key, _ in selector.select(timeout=0.1):
                    data = os.read(key.fd, 65536)
                    if data:
                        output.extend(data)
                        log.write(data)
                    else:
                        selector.unregister(key.fileobj)
                if b"PANIC:" in output or b"FAIL:" in output or b"Unexpected kernel behavior" in output:
                    raise RuntimeError("upper-memory benchmark failed")
                if phase == "login" and b"kernel login:" in output:
                    send("root\n")
                    phase = "shell"
                elif phase == "shell" and re.search(rb"(?:^|\n)[^\r\n]*\$ ", output):
                    send("efi create --pages 4096 --execution el0\n")
                    phase = "runtime"
                elif phase == "runtime":
                    match = re.search(rb"(?:^|\n)(\d+) generation=\d+ execution=el0 state=live pages=4096 ", output)
                    if match:
                        send(f"efi run --runtime {match[1].decode()} /efi/{fixture}.efi\n")
                        phase = "benchmark"
                elif phase == "benchmark":
                    match = re.search(rb"Runtime \d+ generation \d+: EFI_STATUS=0x([0-9a-f]+) valid=(\d+) exit=(-?\d+)\r?\n", output)
                    if match:
                        if (int(match[1], 16), int(match[2]), int(match[3])) != (0, 1, 0):
                            raise RuntimeError("EFI benchmark returned an error: " + match[0].decode())
                        send("poweroff -f\n")
                        phase = "shutdown"
                if process.poll() is not None and not selector.get_map():
                    break
            else:
                raise RuntimeError("benchmark deadline expired during " + phase)
        sample = counter_result(output, label)
        workload = label + expected in output
        if sample is None or not workload or phase != "shutdown" or process.returncode != 0:
            raise RuntimeError("missing completed real EFI upper-memory benchmark")
        ticks, frequency = sample
        if not ticks or not frequency:
            raise RuntimeError("invalid architecture-counter sample")
        print(f"PASS: {description}: {ticks / frequency * 1000:.3f} ms; {ticks} ticks at {frequency} Hz")
        if args.kind == "upper-sparse":
            hot = counter_result(output, b"EFI_UPPER_HOT_BENCH")
            if hot is None or b"EFI_UPPER_HOT_BENCH rounds=256 branches=512" not in output:
                raise RuntimeError("missing sparse upper mapping/TLBI workload")
            hot_ticks, hot_frequency = hot
            if not hot_ticks or hot_frequency != frequency:
                raise RuntimeError("invalid sparse mapping architecture-counter sample")
            print(f"PASS: 256 single-leaf repopulations and TLBIs over 512 retained branches: {hot_ticks / hot_frequency * 1000:.3f} ms")
        if firmware:
            cache = counter_result(output, b"EFI_FIRMWARE_CACHE_BENCH")
            if cache is None or b"EFI_FIRMWARE_CACHE_BENCH pairs=8192 pages=512" not in output:
                raise RuntimeError("missing actual cache maintenance workload")
            cache_ticks, cache_frequency = cache
            if not cache_ticks or not cache_frequency:
                raise RuntimeError("invalid cache architecture-counter sample")
            print(f"PASS: 8192 firmware DC/IC pairs, 512 pages: {cache_ticks / cache_frequency * 1000:.3f} ms")
    finally:
        selector.close()
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        process.stdin.close()
        process.stdout.close()


if __name__ == "__main__":
    def cancelled(signum, _frame):
        raise SystemExit(f"EFI memory benchmark cancelled by signal {signum}")

    signal.signal(signal.SIGTERM, cancelled)
    signal.signal(signal.SIGHUP, cancelled)
    run()

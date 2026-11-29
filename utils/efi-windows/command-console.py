#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require fresh native Windows command output through real keyboard and USB I/O."""

import argparse
import json
from pathlib import Path
import shutil
import signal
import subprocess
import time
import uuid

from keyboard import EfiInputQmp, type_text
from native_console import ConsoleNotReady, NativeConsole
from result_disk import image_spec
from verify_result import validate_result
from acpi_graph import AcpiError, parse_windows_proof, read_bounded


def bind_acpi_case(directory, invocation):
    path = directory / "acpi-case.json"
    try:
        case = json.loads(read_bounded(path, 1024 * 1024).decode("utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise RuntimeError("production ACPI case input is missing") from error
    if case.get("invocation") not in (None, invocation):
        raise RuntimeError("ACPI case already belongs to another invocation")
    case["invocation"] = invocation
    pending = directory / "acpi-case.json.pending"
    if pending.exists():
        raise RuntimeError("ACPI case update is already pending")
    pending.write_text(json.dumps(case, sort_keys=True) + "\n", encoding="utf-8")
    pending.replace(path)


def cancelled(signum, _frame):
    raise SystemExit(f'native command observation cancelled by signal {signum}')


def run_candidates(invocation, scan):
    # Short batch paths leave time for real keyboard input when the desktop
    # appears late. Drive letters are probes, never acceptance evidence; the
    # original exhaustive scan remains the fallback if none of them works.
    # The interpreter handles a missing batch path without a ShellExecute
    # error dialog; /d also keeps unrelated AutoRun commands out of probes.
    paths = ['%ComSpec% /d /c ' + drive + ':\\EFITEST.CMD ' + invocation for drive in ('C', 'D', 'E')]
    return paths + ['%SystemRoot%\\System32\\cmd.exe /d /c ' + scan]


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="Running Windows VM's QMP socket directory")
    parser.add_argument("--result-image", required=True, type=Path, help="Attached isolated FAT16 USB disk seeded with EFITEST.CMD/ID")
    parser.add_argument("--case", required=True, help="Exact EFI-TEST-CASE-* line seeded for this VM")
    parser.add_argument("--version", required=True, help="Expected complete Windows version")
    parser.add_argument("--require-optical", action="store_true", help="Also require native access to the original optical boot manager")
    parser.add_argument("--cpus", type=int, choices=(1, 4), help="Require the actual Windows logical CPU count")
    parser.add_argument("--mcopy", default=shutil.which("mcopy"), help="Host mcopy executable")
    parser.add_argument("--resume-console", action="store_true", help="Type the first attempt into an already focused command window")
    parser.add_argument("--timeout", type=float, default=300, help="Observation time in seconds; failed VMs remain alive")
    parser.add_argument("--snapshot", action="store_true", help="Keep this invocation's latest framebuffer image for diagnosis")
    parser.add_argument("--acpi-proof", action="store_true", help="Require and extract ACPIWIN.BIN for this invocation")
    args = parser.parse_args()
    if not args.mcopy:
        parser.error("mcopy is required; set --mcopy to an existing host executable")
    if args.timeout <= 0:
        parser.error("timeout must be positive")
    directory = args.directory.resolve()
    image = args.result_image.resolve()
    if not image.is_file():
        parser.error("result image does not exist")
    partition = image_spec(image)
    token = uuid.uuid4().hex
    destination = directory / ("windows-command-" + token + ".txt")
    qmp = EfiInputQmp(str(directory / "qmp.sock"))
    command = "for %d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %d:\\EFITEST.CMD call %d:\\EFITEST.CMD " + token
    candidates = run_candidates(token, command)
    console = NativeConsole(qmp, directory)
    deadline = time.monotonic() + args.timeout
    next_attempt = 0
    attempts = 0
    submissions = 0
    next_snapshot = 0
    snapshot = directory / ("windows-command-" + token + ".ppm")
    last_error = "the guest has not published a result"
    print(f"OBSERVING: case={args.case} invocation={token}", flush=True)
    try:
        while time.monotonic() < deadline:
            status = qmp.command("query-status")
            if not status["running"]:
                raise RuntimeError(f"guest stopped: {status}; use its existing debugger to diagnose it")
            if args.snapshot and time.monotonic() >= next_snapshot:
                qmp.command("screendump", {"filename": str(snapshot)})
                next_snapshot = time.monotonic() + 30
            result = subprocess.run(
                [args.mcopy, "-i", partition, "::EFIRESULT.TXT", "-"],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=5,
            )
            if result.returncode == 0:
                try:
                    optical = validate_result(result.stdout, args.case, args.version, args.require_optical, token, args.cpus)
                    if args.acpi_proof:
                        if result.stdout.splitlines().count(b"EFI-ACPI-DUMP-V1") != 1:
                            raise RuntimeError("ACPI proof completion marker is missing")
                        proof_result = subprocess.run(
                            [args.mcopy, "-i", partition, "::ACPIWIN.BIN", "-"],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=5,
                        )
                        if proof_result.returncode:
                            raise RuntimeError("Windows did not publish ACPIWIN.BIN")
                        try:
                            proof = parse_windows_proof(proof_result.stdout, args.case, token)
                        except AcpiError as error:
                            raise RuntimeError("invalid Windows ACPI proof: " + str(error)) from error
                        if not proof.records:
                            raise RuntimeError("Windows ACPI proof contains no tables")
                        bind_acpi_case(directory, token)
                        proof_path = directory / "ACPIWIN.BIN"
                        if proof_path.exists():
                            raise RuntimeError("refusing to overwrite an ACPI proof from another invocation")
                        proof_path.write_bytes(proof_result.stdout)
                except RuntimeError as error:
                    # Once this invocation has reached the command end marker,
                    # a malformed ACPI proof is terminal.  Do not overwrite it
                    # with a later command attempt or an older FAT result.
                    if args.acpi_proof and result.stdout.count(("EFI-COMMAND-RUN-" + token).encode()) == 1 and b"EFI-WINPE-COMMAND-END" in result.stdout:
                        raise
                    last_error = str(error)
                else:
                    if args.acpi_proof:
                        result_path = directory / "EFIRESULT.TXT"
                        if result_path.exists():
                            raise RuntimeError("refusing to overwrite EFIRESULT.TXT from another invocation")
                        result_path.write_bytes(result.stdout)
                    destination.write_bytes(result.stdout)
                    print(f"PASS: Windows {args.version}, native USB writes and fresh command execution", flush=True)
                    for marker in optical:
                        print("PASS: " + marker, flush=True)
                    print(f"RESULT: {destination}", flush=True)
                    return
            if time.monotonic() >= next_attempt:
                attempts += 1
                try:
                    if attempts == 1 and args.resume_console:
                        type_text(qmp, command, enter=True)
                    else:
                        console.launch(candidates[min(submissions, len(candidates) - 1)],
                                       min(deadline, time.monotonic() + 120), 'native-input')
                except (ConsoleNotReady, subprocess.TimeoutExpired) as error:
                    last_error = str(error)
                    print(f'WAITING: native command attempt {attempts}: {error}', flush=True)
                    next_attempt = time.monotonic() + 1
                else:
                    submissions += 1
                    last_error = 'the guest has not published the current invocation after command submission'
                    print(f"SUBMITTED: native command attempt {attempts}; FAT acceptance pending", flush=True)
                    next_attempt = time.monotonic() + 30
            time.sleep(0.25)
        raise RuntimeError("observation ended without fresh Windows acceptance: " + last_error)
    finally:
        qmp.close()


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, cancelled)
    signal.signal(signal.SIGHUP, cancelled)
    try:
        run()
    except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
        raise SystemExit(f"INCOMPLETE: {error}; existing VM retained")

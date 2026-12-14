#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Require actual EFI EBS, saved firmware MMU activation and independent RS."""

import argparse
import os
import re
import selectors
import subprocess
import time
import signal
from handoff_diagnostics import capture_handoff
from handoff_observer import HandoffObserver, capture_failure


def context_result(output, runtime_id):
    pattern = (
        rb"Runtime " + runtime_id.encode() + rb" generation \d+: EFI_STATUS=(0x[0-9a-fA-F]+)"
        rb" valid=(\d+) exit=(-?\d+)\r?\n"
    )
    returned = re.search(pattern, output)
    if not returned:
        return None
    completed = (int(returned[1], 16), int(returned[2]), int(returned[3])) == (0, 1, 0)
    markers = (b"EFI_EL2_BANKS_PASS:", b"EFI_HVC_BOOT_EXIT_CONTEXT_PASS:")
    return completed and all(marker in output for marker in markers)


def run():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--log", required=True)
    parser.add_argument("--cpus", type=int, choices=(1, 4), required=True)
    parser.add_argument("--mmu", choices=("on", "off"), default="on")
    parser.add_argument("--diagnostics", help="Capture handoff checkpoints if the EFI application returns")
    parser.add_argument("--kernel-elf", help="Matching ELF for the optional checkpoint capture")
    parser.add_argument("--execution", choices=("el0", "el1"), default="el0")
    parser.add_argument("--target-level", type=int, choices=(1, 2), default=1)
    parser.add_argument("--gdb-socket")
    parser.add_argument("--el2-context", action="store_true")
    parser.add_argument("--hvc-boot-exit", action="store_true")
    parser.add_argument("--runtime-fault", action="store_true",
                        help="run the post-EBS retained-vector fault fixture")
    parser.add_argument("--runtime-reset", action="store_true",
                        help="require the production Runtime fault conduit to reboot")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.el2_context and (args.execution != "el0" or args.target_level != 2):
        parser.error("--el2-context requires software execution and physical EL2 handoff")
    if args.hvc_boot_exit and (args.execution != "el0" or args.target_level != 2):
        parser.error("--hvc-boot-exit requires software execution and physical EL2 handoff")
    if args.runtime_fault and (args.execution != "el0" or args.target_level != 1):
        parser.error("--runtime-fault requires a physical EL1 handoff")
    if args.runtime_reset and not args.runtime_fault:
        parser.error("--runtime-reset requires --runtime-fault")
    stem = "RuntimeFault" if args.runtime_fault else ("MmuHvcHandoff" if args.hvc_boot_exit else "MmuHandoff")
    runtime_pages = 8192
    fixture = stem + ("Off" if args.mmu == "off" else "") + ".efi"
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    output = bytearray()
    phase = "login"
    deadline = time.monotonic() + 90
    observer = None
    runtime_id = None
    handoff_start = 0
    runtime_range_seen = False
    runtime_checkpoint_seen = False

    def send(text):
        process.stdin.write(text.encode())
        process.stdin.flush()

    try:
        if args.gdb_socket:
            if not args.kernel_elf:
                raise RuntimeError('physical-level verification requires the matching kernel ELF')
            if not args.runtime_fault:
                observer = HandoffObserver(
                    process, args.gdb_socket, args.kernel_elf, args.target_level,
                    args.log + '.level.log', require_service_return=args.hvc_boot_exit,
                )
        with open(args.log, "wb", buffering=0) as log:
            while time.monotonic() < deadline:
                if observer is not None:
                    observer.check_early_return()
                for key, _ in selector.select(timeout=0.1):
                    data = os.read(key.fd, 65536)
                    if data:
                        output.extend(data)
                        log.write(data)
                    else:
                        selector.unregister(key.fileobj)
                if b"PANIC:" in output or b"FAIL:" in output or b"Unexpected kernel behavior" in output:
                    raise RuntimeError("EFI MMU physical continuation failed")
                if phase == "login" and re.search(rb"login: ?$", output):
                    send("root\n")
                    phase = "shell"
                if phase == "shell" and re.search(rb"(?:^|\n)[^\r\n]*[#$] ?$", output):
                    send(f"efi create --pages {runtime_pages} --execution {args.execution}\n")
                    phase = "runtime"
                if phase == "runtime":
                    pattern = rb"(?:^|\n)(\d+) generation=\d+ execution=" + args.execution.encode() + rb" state=live pages=" + str(runtime_pages).encode() + rb" "
                    match = re.search(pattern, output)
                    if match:
                        runtime_id = match[1].decode()
                        if args.el2_context:
                            send(f"efi run --runtime {runtime_id} /efi/El2Context.efi\n")
                            phase = "context"
                        else:
                            handoff_start = len(output)
                            send(f"efi run --runtime {runtime_id} /efi/{fixture} {args.cpus}\n")
                            phase = "handoff"
                if phase == "context":
                    completed = context_result(output, runtime_id)
                    if completed is not None:
                        if not completed:
                            raise RuntimeError("logical EL2 context probe did not complete successfully")
                        handoff_start = len(output)
                        send(f"efi run --runtime {runtime_id} /efi/{fixture} {args.cpus}\n")
                        phase = "handoff"
                if args.runtime_fault and phase == "handoff":
                    handoff_output = output[handoff_start:]
                    if b"EFI_RUNTIME_VECTOR_FAULT_RANGE:" in handoff_output:
                        runtime_range_seen = True
                    if runtime_range_seen and re.search(
                            rb"EFI Runtime: retained (?:EL1|EL2) vectors=0x[0-9a-fA-F]+ state=0x[0-9a-fA-F]+\r?\n",
                            handoff_output):
                        runtime_checkpoint_seen = True
                    if runtime_checkpoint_seen and not args.runtime_reset:
                        break
                    if runtime_checkpoint_seen and args.runtime_reset and output.count(
                            b"boot-serial: initialized") >= 2:
                        break
                if not args.runtime_fault and phase == "handoff" and re.search(rb"Runtime \d+ generation \d+: EFI_STATUS=", output[handoff_start:]):
                    if observer is not None:
                        observer.close()
                        observer = None
                    if args.diagnostics:
                        capture_handoff(args.diagnostics, args.kernel_elf)
                    raise RuntimeError("EFI MMU application returned before physical continuation")
                if process.poll() is not None and not selector.get_map():
                    break
            else:
                raise RuntimeError(f"EFI MMU handoff deadline expired during {phase}")
        if args.runtime_fault:
            if args.runtime_reset:
                if not runtime_checkpoint_seen:
                    raise RuntimeError("missing production retained-vector checkpoint")
                if output.count(b"boot-serial: initialized") < 2:
                    raise RuntimeError("production PSCI conduit did not reset the guest")
                print("PASS: production EBS retained-vector reset path rebooted the guest")
                return
            vector_match = re.search(
                rb"EFI Runtime: retained (?:EL1|EL2) vectors=(0x[0-9a-fA-F]+)", output
            )
            state_match = re.search(
                rb"EFI Runtime: retained (?:EL1|EL2) vectors=0x[0-9a-fA-F]+ state=(0x[0-9a-fA-F]{8,})",
                output,
            )
            if vector_match is None or not args.gdb_socket or not args.kernel_elf:
                raise RuntimeError("missing production retained-vector checkpoint")
            vectors = int(vector_match[1], 16)
            state = int(state_match[1], 16) if state_match else None
            if state is None:
                checkpoint_log = args.log + ".checkpoint.gdb.log"
                try:
                    with open(checkpoint_log, "w") as capture:
                        subprocess.run(["gdb", "-batch", "-nx", "-q", args.kernel_elf] +
                                       sum((["-ex", command] for command in [
                                           "set pagination off", f"target remote {args.gdb_socket}",
                                           "info registers x16", "detach",
                                       ]), []),
                                       stdout=capture, stderr=subprocess.STDOUT,
                                       timeout=10, check=False)
                except subprocess.TimeoutExpired:
                    raise RuntimeError("production retained-vector register capture timed out")
                checkpoint = open(checkpoint_log, errors="replace").read()
                register_match = re.search(r"^x16\s+0x([0-9a-fA-F]+)", checkpoint, re.MULTILINE)
                if register_match is None:
                    raise RuntimeError("missing retained state register checkpoint")
                state = int(register_match[1], 16)
            fault_log = args.log + ".fault.gdb.log"
            commands = [
                "set pagination off", f"target remote {args.gdb_socket}",
                f"monitor xp /2gx {state:#x}", f"monitor xp /1gx {state + 32:#x}",
                f"monitor xp /1gx {state + 40:#x}", f"monitor xp /1gx {state + 48:#x}",
                f"monitor xp /1gx {state + 104:#x}", "info registers pc", "detach",
            ]
            deadline = time.monotonic() + 15
            while True:
                try:
                    with open(fault_log, "w") as capture:
                        subprocess.run(["gdb", "-batch", "-nx", "-q", args.kernel_elf] +
                                       sum((["-ex", command] for command in commands), []),
                                       stdout=capture, stderr=subprocess.STDOUT,
                                       timeout=10, check=False)
                except subprocess.TimeoutExpired:
                    raise RuntimeError("production retained-vector GDB capture timed out")
                text = open(fault_log, errors="replace").read()
                if "0x544c465452585541" in text and "0x0000000000000001" in text:
                    break
                if time.monotonic() >= deadline:
                    raise RuntimeError("post-EBS fault was not recorded in retained state")
            def word_at(address):
                match = re.search(rf"^(?:0x)?{address:016x}:\s+0x([0-9a-fA-F]+)", text, re.MULTILINE)
                return int(match[1], 16) if match else None
            esr = word_at(state + 32)
            elr = word_at(state + 40)
            far = word_at(state + 48)
            range_match = re.search(
                rb"EFI_RUNTIME_VECTOR_FAULT_RANGE: start=([0-9a-fA-F]+) end=([0-9a-fA-F]+)", output
            )
            if esr is None or elr is None or far is None or range_match is None:
                raise RuntimeError("post-EBS fault record lacks ESR/FAR/ELR range")
            fault_start = int(range_match[1], 16)
            fault_end = int(range_match[2], 16)
            if far != 0xbeefdeadbeefdead or (esr >> 26) & 0x3f != 0x25 or not fault_start <= elr < fault_end:
                raise RuntimeError(
                    f"unexpected post-EBS fault (esr={esr:#x} far={far:#x} elr={elr:#x} "
                    f"range={fault_start:#x}-{fault_end:#x})"
                )
            pc_match = re.search(r"^pc\s+0x([0-9a-fA-F]+)", text, re.MULTILINE)
            vbar_match = re.search(rf"^{state + 104:016x}:\s+0x([0-9a-fA-F]+)", text, re.MULTILINE)
            if vbar_match is not None and (vectors < 0x1000 or int(vbar_match[1], 16) != vectors):
                vectors = int(vbar_match[1], 16)
            if pc_match is None or vbar_match is None or int(vbar_match[1], 16) != vectors or not (
                    (vectors & ~0xfff) <= int(pc_match[1], 16) < (vectors & ~0xfff) + 0x1000):
                raise RuntimeError("post-EBS fault did not park in the retained vector page")
            print("PASS: production EBS switch installed retained vectors and recorded a post-EBS fault")
            return
        prefix = f"EFI_ARM64_SHADOW_MMU_ON_PASS: physical EL{args.target_level} saved TTBR0 and retained RS".encode()
        if prefix not in output:
            raise RuntimeError("missing actual MMU-on firmware continuation marker")
        if b"EFI_ARM64_PENDING_MMU_PASS: pre-EBS register readback" not in output:
            raise RuntimeError("missing simulated pending register verification")
        if args.el2_context and b"EFI_EL2_BANKS_PASS:" not in output:
            raise RuntimeError("missing repeated EL2/EL1 context switching proof")
        if args.hvc_boot_exit and b"EFI_ARM64_HVC_HANDOFF_PASS:" not in output:
            raise RuntimeError("missing native HVC handler return after actual EBS")
        marker = f"EFI_ARM64_PENDING_MMU_{args.mmu.upper()}_PASS: real EL{args.target_level} registers match pending state".encode()
        if marker not in output:
            raise RuntimeError(f"missing real EL{args.target_level} pending-MMU restoration verification")
        if args.target_level == 2 and b'EFI_ARM64_EL1_BANK_PASS: post-EBS EL2 to EL1 MSR and ERET' not in output:
            raise RuntimeError('missing real post-EBS EL2 to EL1 register-bank and runtime-service verification')
        if args.target_level == 2 and b'EFI_ARM64_RUNTIME_CLOCK_OFFSET_PASS:' not in output:
            raise RuntimeError('missing retained RTC verification after native CNTVOFF changes')
        warning = b"MMU configuration before ExitBootServices is emulated; hardware activation is deferred until handoff"
        if args.execution == 'el1':
            warning = b"guest MMU configuration remains isolated until physical handoff"
        if output.count(warning) != 1:
            raise RuntimeError("pre-EBS MMU warning must appear exactly once despite repeated register writes")
        if f"EFI_ARM64_CPUS_OFF_PASS: {args.cpus-1}".encode() not in output:
            raise RuntimeError("missing actual post-handoff PSCI CPU-off verification")
        if process.returncode != 0:
            raise RuntimeError(f"QEMU returned {process.returncode}")
        if observer is not None:
            observer.check()
        print("PASS: actual EFI EBS restored firmware TTBR0 and exercised retained RS with MMU enabled")
    except BaseException:
        if observer is not None:
            observer.close()
        capture_failure(process, args.gdb_socket, args.kernel_elf, args.log + '.failure.gdb.log')
        raise
    finally:
        if observer is not None:
            observer.close()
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
        raise SystemExit(f'EFI MMU handoff cancelled by signal {signum}')

    signal.signal(signal.SIGTERM, cancelled)
    signal.signal(signal.SIGHUP, cancelled)
    try:
        run()
    except (OSError, RuntimeError) as error:
        raise SystemExit(f"FAIL: {error}")

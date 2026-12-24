#!/usr/bin/env python3
"""Boot a QEMU guest and drive its fastboot image writer from the host."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import threading
import time
import traceback

GUEST_PORT = 5554
SYSTEM_GUID = "11111111-1111-1111-1111-111111111111"
USERDATA_GUID = "22222222-2222-2222-2222-222222222222"
SMALL_GUID = "33333333-3333-3333-3333-333333333333"
HOLES_GUID = "44444444-4444-4444-4444-444444444444"
WEIRD_GUID = "55555555-5555-5555-5555-555555555555"
BOOT_A_GUID = "66666666-6666-6666-6666-666666666666"
BOOT_B_GUID = "77777777-7777-7777-7777-777777777777"
WEIRD_TYPE = "a11d2a7c-d82a-4c2f-8a01-1805240e6626"
DISK_SIZE = 128 << 20
WIRE_TRACE = os.environ.get("FASTBOOT_WIRE_TRACE") == "1"
wire_connection_id = 0


def require_clean_selftest_log(text, context):
    counts = re.findall(r"(\d+)\s+passed,\s*(\d+)\s+failed", text)
    if not counts:
        raise RuntimeError(f"{context} did not report a selftest failure count")
    if re.search(r"(?m)^.*\bFAIL:", text):
        raise RuntimeError(f"{context} reported an explicit FAIL line:\n"
                           f"{text[-4000:]}")
    failures = sum(int(failed) for _, failed in counts)
    if failures:
        raise RuntimeError(f"{context} reported {failures} selftest failures:\n"
                           f"{text[-4000:]}")


def run(args, *, input_data=None, timeout=60):
    return subprocess.run(
        [str(arg) for arg in args], input=input_data, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, timeout=timeout, check=False,
    )


def must_run(args, *, input_data=None, timeout=60):
    result = run(args, input_data=input_data, timeout=timeout)
    if result.returncode:
        raise RuntimeError(
            f"{' '.join(map(str, args))} failed:\n"
            f"{result.stdout.decode(errors='replace')}"
        )
    return result


def pattern(length, seed):
    return bytes((seed + i * 37) & 0xff for i in range(length))


def create_disk(path):
    path.write_bytes(b"")
    os.truncate(path, DISK_SIZE)
    table = (
        "label: gpt\n"
        "start=2048,size=49152,name=system\n"
        "start=51200,size=49152,name=userdata\n"
        "start=100352,size=128,name=small\n"
        "start=100480,size=128,name=persist\n"
        "start=100608,size=128,name=rpmb\n"
        "start=100736,size=128,name=holes\n"
        "start=100864,size=128,name=weird\n"
        "start=100992,size=128,name=boot_a\n"
        "start=101120,size=128,name=boot_b\n"
    )
    must_run(["sfdisk", "--quiet", "--no-reread", "--wipe", "always",
              "--label", "gpt", path], input_data=table.encode())
    for number, guid in ((1, SYSTEM_GUID), (2, USERDATA_GUID),
                         (3, SMALL_GUID), (6, HOLES_GUID),
                         (7, WEIRD_GUID), (8, BOOT_A_GUID),
                         (9, BOOT_B_GUID)):
        must_run(["sfdisk", "--quiet", "--no-reread", "--part-uuid", path,
                  str(number), guid])
    must_run(["sfdisk", "--quiet", "--no-reread", "--part-type", path,
              "7", WEIRD_TYPE])


def make_images(root):
    system = root / "system.raw"
    userdata = root / "userdata.raw"
    too_large = root / "too-large.raw"
    large = root / "userdata.large.raw"
    system.write_bytes(pattern(128 << 10, 3))
    userdata.write_bytes(pattern(64 << 10, 9))
    too_large.write_bytes(pattern(1 << 20, 17))
    large.write_bytes(pattern(4 << 20, 23))
    sparse = root / "system.sparse"
    must_run(["img2simg", system, sparse, "4096"])
    system_zstd = root / "system.zst"
    must_run(["zstd", "-q", "-f", "-19", system, "-o", system_zstd])
    zstd = root / "userdata.zst"
    lz4 = root / "userdata.lz4"
    xz = root / "userdata.xz"
    must_run(["zstd", "-q", "-f", "-19", userdata, "-o", zstd])
    must_run(["lz4", "-q", "-f", "-12", userdata, lz4])
    must_run(["xz", "-q", "-f", "-k", userdata])
    os.replace(str(userdata) + ".xz", xz)
    malformed = root / "malformed.sparse"
    malformed.write_bytes(b"\x3a\xff\x26\xed" + bytes(124))
    holes_base = root / "holes-base.raw"
    holes_base.write_bytes(pattern(16 << 10, 41))
    holes_sparse = root / "holes.sparse"
    holes_sparse.write_bytes(
        struct.pack("<IHHHHIIII", 0xed26ff3a, 1, 0, 28, 12, 4096, 4, 3, 0) +
        struct.pack("<HHII", 0xcac1, 0, 1, 12 + 4096) +
        pattern(4096, 43) + struct.pack("<HHII", 0xcac3, 0, 1, 12) +
        struct.pack("<HHII", 0xcac2, 0, 2, 16) + b"\xbb" * 4)
    trailing = {}
    for name, compressed in (("zstd", zstd), ("lz4", lz4), ("xz", xz)):
        trailing[name] = root / f"userdata.{name}.trailing"
        trailing[name].write_bytes(compressed.read_bytes() + b"trailing")
    return {
        "system": system, "userdata": userdata, "too_large": too_large,
        "large": large,
        "sparse": sparse, "system_zstd": system_zstd,
        "zstd": zstd, "lz4": lz4, "xz": xz,
        "malformed": malformed, "holes_base": holes_base,
        "holes_sparse": holes_sparse, "trailing": trailing,
    }


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def free_port():
    sock = socket.socket()
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


def wire_trace(connection, event, **fields):
    if not WIRE_TRACE:
        return
    text = " ".join(f"{name}={value}" for name, value in fields.items())
    if text:
        text = " " + text
    print(f"fastboot-wire DEBUG mono_us={time.monotonic_ns() // 1000} "
          f"conn={connection} {event}{text}", file=sys.stderr, flush=True)


def selftest_log_probe():
    require_clean_selftest_log("selftest summary: 1 passed, 0 failed", "probe")
    for text in (
            "selftest summary: 0 passed, 0 failed\nERROR: wire FAIL: rejected",
            "selftest summary: 1 passed, 0 failed\nFAIL: relay mismatch"):
        try:
            require_clean_selftest_log(text, "probe")
        except RuntimeError:
            continue
        raise RuntimeError("explicit FAIL line was accepted")
    print("fastboot selftest log parser rejects explicit FAIL lines")


def qemu_command(args, disk, log, port, formal=False, extra_append="",
                 bridge_timeout=5000):
    accel = args.accel or os.environ.get("QEMU_ACCEL") or "tcg"
    cpu = args.cpu or os.environ.get("QEMU_CPU")
    if not cpu:
        cpu = "host" if accel == "kvm" else "cortex-a710"
    machine = args.machine or os.environ.get("QEMU_MACHINE") or \
        "virt,virtualization=off"
    append = ("loglevel=6 rdinit=/bin/fastboot-selftest "
              "fastboot_loopback_test=1 fastboot_test_authorization=1 "
              "install_mode=fastboot "
              f"fastboot_bridge_timeout_ms={bridge_timeout} "
              "fastboot_active_slot=a")
    if os.environ.get("FASTBOOT_TCP_TRACE") == "1":
        append += " fastboot_tcp_trace=1"
    if formal:
        append += " fastboot_selftest_mode=formal"
    if extra_append:
        append += " " + extra_append
    return [
        args.qemu, "-machine", machine, "-accel", accel, "-cpu", cpu,
        "-m", "512", "-smp", "1", "-display", "none", "-no-reboot",
        "-device", "virtio-rng-pci",
        "-kernel", args.build / "kernel.kern",
        "-initrd", args.build / "test-initramfs.cpio",
        "-append", append,
        "-drive", f"file={disk},format=raw,if=virtio",
        "-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{port}-:{GUEST_PORT}",
        "-device", "virtio-net-pci,netdev=net0",
        "-serial", f"file:{log}",
    ]


def run_uid0_claim(args, work):
    disk = work / "uid0-claim.img"
    log = work / "uid0-claim.log"
    create_disk(disk)
    accel = args.accel or os.environ.get("QEMU_ACCEL") or "tcg"
    cpu = args.cpu or os.environ.get("QEMU_CPU")
    if not cpu:
        cpu = "host" if accel == "kvm" else "cortex-a710"
    machine = args.machine or os.environ.get("QEMU_MACHINE") or \
        "virt,virtualization=off"
    append = ("loglevel=6 rdinit=/bin/fastboot-selftest "
              "fastboot_selftest_mode=uid0-claim install_mode=fastboot")
    command = [
        args.qemu, "-machine", machine, "-accel", accel, "-cpu", cpu,
        "-m", "512", "-smp", "1", "-display", "none", "-no-reboot",
        "-device", "virtio-rng-pci",
        "-kernel", args.build / "kernel.kern",
        "-initrd", args.build / "test-initramfs.cpio",
        "-append", append,
        "-drive", f"file={disk},format=raw,if=virtio",
        "-serial", f"file:{log}",
    ]
    process = subprocess.Popen(command, stdout=subprocess.DEVNULL,
                               stderr=subprocess.STDOUT)
    try:
        process.wait(timeout=180)
        text = log.read_text(errors="replace")
        if "fastboot-selftest: unauthorized UID 0 Claim rejected: EACCES" \
                not in text:
            raise RuntimeError(
                "unauthorized UID 0 Claim was not rejected:\n" + text[-4000:])
        print("fastboot unauthorized UID 0 Claim: rejected with EACCES")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def wait_ready(process, log, timeout=180):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if log.exists() and "fastboot-selftest: ready" in log.read_text(
                errors="replace"):
            return
        if process.poll() is not None:
            raise RuntimeError(
                f"QEMU exited before ready:\n{log.read_text(errors='replace')[-4000:]}"
            )
        time.sleep(0.2)
    raise RuntimeError(
        f"QEMU did not become ready:\n{log.read_text(errors='replace')[-4000:]}"
    )


def probe_disconnect(port):
    with socket.create_connection(("127.0.0.1", port), timeout=2):
        pass


def wait_listener(port, timeout=15):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            sock = wire_open(port, timeout=2)
        except (OSError, RuntimeError, TimeoutError):
            pass
        else:
            sock.close()
            return
        time.sleep(0.1)
    raise RuntimeError("fastboot TCP listener did not become ready")


def wire_recv(sock):
    header = b""
    while len(header) < 8:
        part = sock.recv(8 - len(header))
        if not part:
            raise RuntimeError("fastboot TCP connection closed")
        header += part
    length = struct.unpack(">Q", header)[0]
    data = b""
    while len(data) < length:
        part = sock.recv(length - len(data))
        if not part:
            raise RuntimeError("fastboot TCP packet truncated")
        data += part
    return data.decode(errors="replace")


def wire_send(sock, text):
    data = text.encode() if isinstance(text, str) else text
    sock.sendall(struct.pack(">Q", len(data)) + data)


def wire_open(port, timeout=5):
    global wire_connection_id
    last_timeout = None
    for attempt in range(2):
        deadline = time.monotonic() + timeout
        wire_connection_id += 1
        connection = wire_connection_id
        sock = None
        try:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("fastboot TCP handshake deadline expired")
            wire_trace(connection, "connect-start", port=port, attempt=attempt + 1)
            sock = socket.create_connection(("127.0.0.1", port),
                                            timeout=remaining)
            wire_trace(connection, "connect")
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("fastboot TCP handshake deadline expired")
            sock.settimeout(remaining)
            wire_trace(connection, "send", bytes=4, magic="FB01")
            sock.sendall(b"FB01")
            reply = b""
            while len(reply) < 4:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("fastboot TCP handshake deadline expired")
                sock.settimeout(remaining)
                part = sock.recv(4 - len(reply))
                if not part:
                    raise RuntimeError("fastboot TCP connection closed")
                reply += part
                wire_trace(connection, "recv", bytes=len(part),
                           total=len(reply), magic=part.hex())
            if reply != b"FB01":
                raise RuntimeError("fastboot TCP handshake failed")
            sock.settimeout(timeout)
            return sock
        except TimeoutError as error:
            last_timeout = error
            wire_trace(connection, "recv-timeout", error=type(error).__name__)
            if sock is not None:
                sock.close()
            if attempt:
                raise
            continue
        except BaseException:
            if sock is not None:
                sock.close()
            raise
    raise last_timeout


def wire_stage_open_once(port, path, timeout=15):
    data = path.read_bytes()
    sock = wire_open(port, timeout)
    try:
        wire_send(sock, f"download:{len(data):08x}")
        if not wire_recv(sock).startswith("DATA"):
            raise RuntimeError("staging download was not accepted")
        for start in range(0, len(data), 64 << 10):
            wire_send(sock, data[start:start + (64 << 10)])
        if not wire_recv(sock).startswith("OKAY"):
            raise RuntimeError("staging download was not acknowledged")
        return sock
    except BaseException:
        sock.close()
        raise


def wire_stage_open(port, path, timeout=15, attempts=4):
    last = None
    for _ in range(attempts):
        try:
            return wire_stage_open_once(port, path, timeout)
        except (RuntimeError, OSError) as error:
            last = error
            time.sleep(0.5)
    raise RuntimeError(f"staging failed after {attempts} attempts: {last}")


def wire_flash_sock(sock, partition="system"):
    wire_send(sock, f"flash:{partition}")
    sock.settimeout(60)
    return wire_recv(sock)


def wire_command_sock(sock, command):
    wire_send(sock, command)
    sock.settimeout(60)
    return wire_recv(sock)


def wire_stage(port, path, attempts=3):
    last = None
    for _ in range(attempts):
        try:
            sock = wire_stage_open(port, path)
        except (RuntimeError, OSError) as error:
            last = error
            time.sleep(0.5)
            continue
        sock.close()
        return
    raise RuntimeError(f"staging failed after {attempts} attempts: {last}")


def wire_flash(port, partition="system", timeout=5):
    sock = wire_open(port, timeout)
    wire_send(sock, f"flash:{partition}")
    reply = wire_recv(sock)
    sock.close()
    return reply


def wire_flash_image(port, partition, path, decoded_digest):
    sock = wire_stage_open(port, path)
    reply = wire_command_sock(sock, "oem image-sha256 " + decoded_digest)
    if not reply.startswith("OKAY"):
        sock.close()
        raise RuntimeError(f"expected image digest was rejected: {reply}")
    reply = wire_flash_sock(sock, partition)
    sock.close()
    return reply


def wire_flash_rejected(port, partition="system", attempts=4,
                        description="rejected staging"):
    last = None
    for _ in range(attempts):
        try:
            reply = wire_flash(port, partition, timeout=15)
        except (RuntimeError, OSError) as error:
            last = error
            raise RuntimeError(
                f"{description} produced no protocol FAIL: {last}") from error
        if not reply.startswith("FAIL"):
            raise RuntimeError(f"{description} was not rejected: {reply}")
        return reply
    raise RuntimeError(f"no rejection reply after {attempts} attempts: {last}")


def require_fail(reply, description):
    if not reply.startswith("FAIL"):
        raise RuntimeError(f"{description} did not return FAIL: {reply!r}")
    return reply


def wire_manifest(port, path, expect_fail):
    sock = wire_open(port)
    data = path.read_bytes()
    wire_send(sock, f"download:{len(data):08x}")
    if not wire_recv(sock).startswith("DATA"):
        raise RuntimeError("manifest download was not accepted")
    for start in range(0, len(data), 64 << 10):
        wire_send(sock, data[start:start + (64 << 10)])
    if not wire_recv(sock).startswith("OKAY"):
        raise RuntimeError("manifest download was not acknowledged")
    reply = wire_command_sock(sock, "oem install-manifest")
    sock.close()
    if expect_fail and not reply.startswith("FAIL"):
        raise RuntimeError(f"bad manifest was not rejected: {reply}")
    if not expect_fail and not reply.startswith("OKAY"):
        raise RuntimeError(f"good manifest was rejected: {reply}")
    return reply


def wait_not_downloading(args, port):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        if getvar(args, port, "install-state") != "download":
            return
        time.sleep(0.2)
    raise RuntimeError("download state did not recover after abort")


def network_regressions(args, port):
    for _ in range(3):
        sock = wire_open(port)
        wire_send(sock, "download:00000004")
        if not wire_recv(sock).startswith("DATA"):
            raise RuntimeError("complete-download probe was not accepted")
        wire_send(sock, b"abcd")
        if not wire_recv(sock).startswith("OKAY"):
            raise RuntimeError("complete-download probe was not acknowledged")
        sock.close()
        if "0.4" not in fastboot(args, port, "getvar", "version"):
            raise RuntimeError("listener lost after a completed download")
        if getvar(args, port, "install-state") == "download":
            raise RuntimeError("completed staged image leaked across teardown")

    sock = wire_open(port)
    wire_send(sock, "download:00004000")
    if not wire_recv(sock).startswith("DATA"):
        raise RuntimeError("download begin was not accepted")
    sock.close()
    wait_not_downloading(args, port)

    sock = wire_open(port)
    wire_send(sock, "download:00000004")
    if not wire_recv(sock).startswith("DATA"):
        raise RuntimeError("short download begin was not accepted")
    wire_send(sock, b"12345")
    if not wire_recv(sock).startswith("FAILdownload overrun"):
        raise RuntimeError("overrun did not return an explicit FAIL")
    sock.close()
    wait_not_downloading(args, port)

    sock = wire_open(port)
    wire_send(sock, "download:10000001")
    if not wire_recv(sock).startswith("FAIL"):
        raise RuntimeError("oversized download begin was accepted")
    wire_send(sock, "getvar:version")
    if not wire_recv(sock).startswith("OKAY"):
        raise RuntimeError("connection lost after rejected download begin")
    sock.close()

    stalled = socket.create_connection(("127.0.0.1", port), timeout=5)
    def slowloris():
        for byte in b"FB01":
            try:
                stalled.sendall(bytes([byte]))
            except OSError:
                break
            time.sleep(2)
    threading.Thread(target=slowloris, daemon=True).start()
    if "0.4" not in fastboot(args, port, "getvar", "version"):
        raise RuntimeError("listener did not survive a stalled handshake")
    stalled.close()

    reset = wire_open(port)
    wire_send(reset, "getvar:version")
    reset.close()
    if "0.4" not in fastboot(args, port, "getvar", "version"):
        raise RuntimeError("listener died on reset during response")


def fastboot(args, port, *command, expect=0, timeout=120):
    command = tuple(str(item) for item in command)
    result = run([args.fastboot, "-s", f"tcp:127.0.0.1:{port}", *command],
                 timeout=timeout)
    text = result.stdout.decode(errors="replace")
    if expect == 0 and result.returncode:
        raise RuntimeError(f"fastboot {' '.join(command)} failed:\n{text}")
    if expect != 0 and result.returncode == 0:
        raise RuntimeError(
            f"fastboot {' '.join(command)} unexpectedly passed:\n{text}"
        )
    if expect != 0 and "remote:" not in text:
        raise RuntimeError(
            f"fastboot {' '.join(command)} did not return a protocol FAIL:\n{text}"
        )
    return text


def fastboot_done(args, port):
    try:
        fastboot(args, port, "oem", "done", timeout=30)
    except RuntimeError as error:
        if "Status read failed" not in str(error):
            raise


def getvar(args, port, name):
    text = fastboot(args, port, "getvar", name)
    for line in text.splitlines():
        if line.startswith(name + ":"):
            return line.split(":", 1)[1].strip()
    raise RuntimeError(f"missing getvar {name}: {text}")


def initial_install_sequence(args, port, negative=True):
    manifest = Path(__file__).resolve().parent.parent / \
        "tests/fastboot/install.conf"
    bad_manifest = Path(__file__).resolve().parent.parent / \
        "tests/fastboot/install-bad-guid.conf"

    if "aux" not in fastboot(args, port, "getvar", "product"):
        raise RuntimeError("product stayed unavailable across CLI sessions")
    if not args.skip_bridge_abi:
        fastboot(args, port, "oem", "test-bridge-abi")
    fastboot(args, port, "oem", "install-commit", expect=1)
    if getvar(args, port, "install-committed") != "0":
        raise RuntimeError("failed install-commit changed the committed state")
    if int(getvar(args, port, "install-failed")) < 1:
        raise RuntimeError("install-failed did not count a rejected commit")
    if not getvar(args, port, "install-error"):
        raise RuntimeError("install-error did not retain the last failure")
    if negative:
        wire_manifest(port, bad_manifest, True)
    wire_manifest(port, manifest, False)


def verify_partition(disk, start, expected):
    with disk.open("rb") as file:
        file.seek(start * 512)
        actual = file.read(len(expected))
    if actual != expected:
        raise RuntimeError(f"partition data mismatch at sector {start}")


def verify_partition_zero(disk, start, length):
    with disk.open("rb") as file:
        file.seek(start * 512)
        actual = file.read(length)
    if actual != bytes(length):
        raise RuntimeError(f"formal-mode write changed sector {start}")


def command_plan(args, images, port):
    initial_install_sequence(args, port)
    fastboot(args, port, "oem", "sha256", digest(images["holes_base"]))
    fastboot(args, port, "flash", "boot_b", images["holes_base"])
    fastboot(args, port, "erase", "boot_b")
    failed = fastboot(args, port, "flash", "boot_a", images["holes_base"],
                      expect=1)
    if "policy" not in failed:
        raise RuntimeError(f"active-slot flash was not rejected by policy: {failed}")
    failed = fastboot(args, port, "erase", "boot_a", expect=1)
    if "policy" not in failed:
        raise RuntimeError(f"active-slot erase was not rejected by policy: {failed}")
    fastboot(args, port, "oem", "test-active-slot", "b")
    if getvar(args, port, "current-slot") != "b":
        raise RuntimeError("current-slot did not follow the active slot")
    fastboot(args, port, "oem", "sha256", digest(images["holes_base"]))
    fastboot(args, port, "flash", "boot_a", images["holes_base"])
    failed = fastboot(args, port, "flash", "boot_b", images["holes_base"],
                      expect=1)
    if "policy" not in failed:
        raise RuntimeError(f"active-b flash was not rejected: {failed}")
    failed = fastboot(args, port, "erase", "boot_b", expect=1)
    if "policy" not in failed:
        raise RuntimeError(f"active-b erase was not rejected: {failed}")
    fastboot(args, port, "erase", "boot_a")
    fastboot(args, port, "oem", "test-active-slot", "none")
    missing_slot = fastboot(args, port, "getvar", "current-slot")
    if "FAILED" not in missing_slot:
        raise RuntimeError("missing active slot was reported as valid")
    failed = fastboot(args, port, "flash", "boot_a", images["holes_base"],
                      expect=1)
    if "policy" not in failed:
        raise RuntimeError(f"missing active slot did not fail closed: {failed}")
    fastboot(args, port, "oem", "test-active-slot", "a")
    fastboot(args, port, "oem", "sha256", digest(images["holes_base"]))
    holes_sock = wire_stage_open(port, images["holes_base"])
    wire_command_sock(holes_sock, "oem image-sha256 " +
                      digest(images["holes_base"]))
    holes_reply = wire_flash_sock(holes_sock, "holes")
    if not holes_reply.startswith("OKAY"):
        raise RuntimeError(
            f"raw holes flash failed: {holes_reply} "
            f"error={getvar(args, port, 'install-error')}")
    holes_sock.close()
    fastboot(args, port, "oem", "sha256", digest(images["holes_sparse"]))
    holes_sock = wire_stage_open(port, images["holes_sparse"])
    wire_command_sock(holes_sock, "oem image-sha256 " +
                      "3394b4dc60ff550e4a12215bbbe4303b781a2fad0b55978af15c27b3f563ff28")
    holes_reply = wire_flash_sock(holes_sock, "holes")
    if not holes_reply.startswith("OKAY"):
        raise RuntimeError(f"sparse holes flash failed: {holes_reply}")
    holes_sock.close()
    flashes = int(getvar(args, port, "install-flashes"))
    fastboot(args, port, "oem", "test-delay", "8000")
    fastboot(args, port, "oem", "sha256", digest(images["holes_base"]))
    holes_sock = wire_stage_open(port, images["holes_base"])
    wire_command_sock(holes_sock, "oem image-sha256 " +
                      digest(images["holes_base"]))
    timed_out = wire_flash_sock(holes_sock, "holes")
    holes_sock.close()
    if not timed_out.startswith("FAIL") or \
            "target state unknown" not in timed_out:
        raise RuntimeError(f"flash timeout did not report FAIL state: {timed_out}")
    time.sleep(10)
    if int(getvar(args, port, "install-flashes")) != flashes + 1:
        raise RuntimeError("slow flash did not finish after the bridge timeout")
    fastboot(args, port, "getvar", "version")
    for image, partition in ((images["sparse"], "system"),
                             (images["zstd"], "userdata")):
        fastboot(args, port, "oem", "sha256", digest(image))
        if partition == "userdata":
            reply = wire_flash_image(port, partition, image,
                                     digest(images["userdata"]))
            if not reply.startswith("OKAY"):
                raise RuntimeError(f"compressed userdata flash failed: {reply}")
        else:
            fastboot(args, port, "flash", partition, image)
    fastboot(args, port, "oem", "sha256", "00" * 32)
    fastboot(args, port, "flash", "system", images["sparse"], expect=1)
    fastboot(args, port, "oem", "sha256", digest(images["lz4"]))
    reply = wire_flash_image(port, "userdata", images["lz4"],
                             digest(images["userdata"]))
    if not reply.startswith("OKAY"):
        raise RuntimeError(f"lz4 userdata flash failed: {reply}")
    for compressed in images["trailing"].values():
        fastboot(args, port, "oem", "sha256", digest(compressed))
        fastboot(args, port, "flash", "userdata", compressed, expect=1)
    fastboot(args, port, "erase", "small")
    failed = fastboot(args, port, "erase", "weird", expect=1)
    if "policy" not in failed:
        raise RuntimeError(f"erase policy reason missing: {failed}")
    if "policy" not in getvar(args, port, "install-error"):
        raise RuntimeError("protected type GUID erase did not report policy")
    fastboot(args, port, "oem", "sha256", digest(images["holes_base"]))
    failed = fastboot(args, port, "flash", "weird", images["holes_base"],
                      expect=1)
    if "policy" not in failed:
        raise RuntimeError(f"flash policy reason missing: {failed}")
    if "policy" not in getvar(args, port, "install-error"):
        raise RuntimeError("protected type GUID flash did not report policy")
    fastboot(args, port, "oem", "sha256", digest(images["xz"]))
    reply = wire_flash_image(port, "userdata", images["xz"],
                             digest(images["userdata"]))
    if not reply.startswith("OKAY"):
        raise RuntimeError(f"xz userdata flash failed: {reply}")
    reply = wire_flash_image(port, "userdata", images["large"],
                             digest(images["large"]))
    if not reply.startswith("OKAY"):
        raise RuntimeError(f"large userdata flash failed: {reply}")
    fastboot(args, port, "flash", "persist", images["system"], expect=1)
    fastboot(args, port, "flash", "small", images["too_large"], expect=1)
    fastboot(args, port, "flash", "system", images["malformed"], expect=1)
    verify_unsupported(args, port)
    fastboot_done(args, port)


def verify_unsupported(args, port):
    fastboot(args, port, "reboot", expect=1)
    fastboot(args, port, "oem", "install-commit", expect=1)
    if getvar(args, port, "install-committed") != "0":
        raise RuntimeError("unsupported install-commit changed committed state")
    if not getvar(args, port, "install-error"):
        raise RuntimeError("unsupported install-commit did not retain an error")
    status = fastboot(args, port, "oem", "status")
    for line in ("install-state=", "install-committed=0",
                 "install-flashes=", "install-failed=", "install-error="):
        if line not in status:
            raise RuntimeError(f"oem status INFO missing {line!r}: {status}")


def run_unsupported(args, work):
    disk = work / "unsupported.img"
    log = work / "unsupported.log"
    create_disk(disk)
    port = free_port()
    process = subprocess.Popen(
        qemu_command(args, disk, log, port), stdout=subprocess.DEVNULL,
        stderr=subprocess.STDOUT,
    )
    try:
        wait_ready(process, log)
        wait_listener(port)
        initial_install_sequence(args, port)
        verify_unsupported(args, port)
        fastboot_done(args, port)
        print("fastboot reboot and install-commit: rejected with ENOTSUP")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def run_formal(args, work):
    disk = work / "formal.img"
    log = work / "formal.log"
    create_disk(disk)
    port = free_port()
    process = subprocess.Popen(
        qemu_command(args, disk, log, port, formal=True),
        stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT,
    )
    try:
        wait_ready(process, log)
        wait_listener(port)
        probe_disconnect(port)
        if "mode=formal" not in log.read_text(errors="replace"):
            raise RuntimeError("guest did not enter formal mode")
        if "0.4" not in fastboot(args, port, "getvar", "version"):
            raise RuntimeError("formal loopback lost the kernel version reply")
        fastboot(args, port, "oem", "install-manifest", expect=1)
        fastboot(args, port, "oem", "install-commit", expect=1)
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
    verify_partition_zero(disk, 2048, 49152 * 512)
    verify_partition_zero(disk, 51200, 49152 * 512)


def run_limits(args, work):
    disk = work / "limits.img"
    log = work / "limits.log"
    create_disk(disk)
    images = make_images(work)
    port = free_port()
    mount = Path(__file__).resolve().parent.parent
    manifest = mount / "tests/fastboot/install.conf"
    append = ("fastboot_tcp_session_timeout_ms=10000 "
              "fastboot_tcp_download_timeout_ms=2000 "
              "fastboot_tcp_staged_timeout_ms=1200")
    process = subprocess.Popen(
        qemu_command(args, disk, log, port, extra_append=append),
        stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT,
    )
    try:
        wait_ready(process, log)
        wait_listener(port)
        initial_install_sequence(args, port)
        consecutive = wire_open(port)
        wire_send(consecutive, "download:00000004")
        if not wire_recv(consecutive).startswith("DATA"):
            raise RuntimeError("first consecutive download was not accepted")
        wire_send(consecutive, b"abcd")
        if not wire_recv(consecutive).startswith("OKAY"):
            raise RuntimeError("first consecutive download was not acknowledged")
        wire_send(consecutive, "download:00000001")
        if not wire_recv(consecutive).startswith("DATA"):
            raise RuntimeError("second download did not revoke the old stage")
        wire_send(consecutive, b"z")
        if not wire_recv(consecutive).startswith("OKAY"):
            raise RuntimeError("second consecutive download was not acknowledged")
        consecutive.close()
        fastboot(args, port, "oem", "test-download-delay", "2500")
        late = wire_open(port)
        wire_send(late, "download:00000004")
        if not wire_recv(late).startswith("DATA"):
            raise RuntimeError("late-OKAY download was not accepted")
        wire_send(late, b"abcd")
        late.settimeout(5)
        try:
            late_reply = wire_recv(late)
        except (RuntimeError, OSError):
            late_reply = None
        if late_reply is not None and not late_reply.startswith("FAIL"):
            raise RuntimeError(f"late download reply was {late_reply!r}")
        time.sleep(1.0)
        if getvar(args, port, "install-state") != "idle":
            raise RuntimeError("late OKAY created a staged image")
        late.close()
        fastboot(args, port, "oem", "test-download-delay", "100")
        wire_stage(port, images["system"])

        bad_order = wire_open(port)
        reply = wire_command_sock(
            bad_order, "oem image-sha256 " + digest(images["system"]))
        bad_order.close()
        if not reply.startswith("FAIL"):
            raise RuntimeError("image-sha256 before download was accepted")

        sock = wire_stage_open(port, images["system"])
        wrong = "00" * 32
        reply = wire_command_sock(sock, "oem image-sha256 " + wrong)
        if not reply.startswith("OKAY"):
            raise RuntimeError(f"host digest was not accepted: {reply}")
        reply = wire_flash_sock(sock, "system")
        sock.close()
        require_fail(reply, "mismatched host digest")
        verify_partition_zero(disk, 2048, 49152 * 512)

        sock = wire_stage_open(port, images["system"])
        reply = wire_command_sock(sock, "flash:forbidden")
        sock.close()
        if not reply.startswith("FAIL"):
            raise RuntimeError("unauthorized flash was not rejected")
        if getvar(args, port, "install-state") != "idle":
            raise RuntimeError("rejected flash left staging alive")
        where = wire_stage(port, images["system"])
        require_fail(wire_flash(port, "system"),
                     "rejected flash image crossed connections")
        verify_partition_zero(disk, 2048, 49152 * 512)

        fastboot(args, port, "oem", "test-space", "41943040")
        positive_sock = wire_stage_open(port, images["holes_base"])
        wire_command_sock(positive_sock, "oem image-sha256 " +
                          digest(images["holes_base"]))
        positive = wire_flash_sock(positive_sock, "boot_b")
        positive_sock.close()
        if not positive.startswith("OKAY"):
            raise RuntimeError(f"small update in large partition failed: {positive}")
        verify_partition(disk, 101120, images["holes_base"].read_bytes())
        fastboot(args, port, "oem", "test-space", "33554432")
        try:
            low_sock = wire_stage_open(port, images["holes_base"])
        except RuntimeError:
            low_sock = None
        if low_sock is not None:
            wire_command_sock(low_sock, "oem image-sha256 " +
                              digest(images["holes_base"]))
            low = wire_flash_sock(low_sock, "boot_b")
            low_sock.close()
            require_fail(low, "low-space flash")
        verify_partition(disk, 101120, images["holes_base"].read_bytes())
        fastboot(args, port, "oem", "test-space", "default")

        sock = wire_stage_open(port, images["system"])
        wire_send(sock, "flash:forbidden")
        sock.close()
        time.sleep(0.2)
        if getvar(args, port, "install-state") != "idle":
            raise RuntimeError("reply-loss flash left staging alive")
        require_fail(wire_flash(port, "system"),
                     "reply-loss image crossed connections")

        fastboot(args, port, "oem", "test-writer-guid",
                 "00000000-0000-0000-0000-000000000000")
        ident_sock = wire_stage_open(port, images["system"])
        ident = wire_flash_sock(ident_sock, "system")
        ident_sock.close()
        require_fail(ident, "mismatched target GUID")
        verify_partition_zero(disk, 2048, 49152 * 512)
        fastboot(args, port, "oem", "test-writer-guid", "clear")

        recover_sock = wire_stage_open(port, images["system"])
        recovered = wire_flash_sock(recover_sock, "system")
        recover_sock.close()
        if not recovered.startswith("OKAY"):
            raise RuntimeError(f"fastboot did not recover after teardown: {recovered}")
        verify_partition(disk, 2048, images["system"].read_bytes())
        if not args.skip_abort:
            sock = wire_stage_open(port, images["system"])
            abort_text = wire_command_sock(sock, "oem test-abort")
            sock.close()
            if not abort_text.startswith("FAIL") or \
                    "cancel" not in abort_text.lower():
                raise RuntimeError(
                    f"bridge Abort did not cancel the pending request: {abort_text}"
                )
            if getvar(args, port, "install-state") != "idle":
                raise RuntimeError("bridge Abort left daemon staging alive")
            wire_flash_rejected(port, description="aborted staging")
            wire_manifest(port, manifest, False)

        sock = wire_stage_open(port, images["system"])
        token_reply = wire_command_sock(sock, "oem test-token")
        sock.close()
        if not token_reply.startswith("OKAY"):
            raise RuntimeError(f"staged token was not enforced: {token_reply}")
        if getvar(args, port, "install-state") != "idle":
            raise RuntimeError("staged token rejection left image state")
        wire_flash_rejected(port, description="rejected staged token")

        wire_stage(port, images["system"])
        idle = wire_open(port)
        time.sleep(0.3)
        try:
            idle_reply = wire_command_sock(idle, "flash:system")
        except (RuntimeError, OSError) as error:
            raise RuntimeError(
                f"cross-connection staging was not rejected: {error}") from error
        idle.close()
        require_fail(idle_reply, "cross-connection staging")

        wire_stage(port, images["system"])
        for _ in range(3):
            idle = wire_open(port)
            time.sleep(0.2)
            idle.close()
        wire_flash_rejected(port, description="reconnect-extended staging")

        expiry_initial = pattern(128 << 10, 0xA5)
        with disk.open("r+b") as image:
            image.seek(2048 * 512)
            image.write(expiry_initial)
        held = wire_stage_open(port, images["system"])
        time.sleep(1.6)
        try:
            held_reply = wire_command_sock(held, "flash:system")
        except RuntimeError as error:
            if "connection closed" not in str(error):
                raise
            held_reply = None
            if getvar(args, port, "install-state") != "idle":
                raise RuntimeError(
                    f"expired staging left state behind: {error}") from error
            require_fail(wire_flash(port, "system"),
                         "expired staging after disconnect")
            verify_partition(disk, 2048, expiry_initial)
        except (ConnectionResetError, BrokenPipeError):
            held_reply = None
            if getvar(args, port, "install-state") != "idle":
                raise RuntimeError("expired staging left state behind")
            require_fail(wire_flash(port, "system"),
                         "expired staging after reset")
            verify_partition(disk, 2048, expiry_initial)
        held.close()
        if held_reply is not None:
            require_fail(held_reply, "expired staging")
            verify_partition(disk, 2048, expiry_initial)

        sock = wire_stage_open(port, images["system"])
        success = wire_flash_sock(sock)
        sock.close()
        if not success.startswith("OKAY"):
            raise RuntimeError(f"same-connection staging failed: {success}")
        verify_partition(disk, 2048, images["system"].read_bytes())

        replaced = work / "replaced.conf"
        replaced.write_text(
            f"partition system {SYSTEM_GUID} "
            f"{digest(images['holes_base'])}\n")
        wire_manifest(port, replaced, False)
        old_sock = wire_stage_open(port, images["system"])
        old_digest = wire_command_sock(old_sock, "oem image-sha256 " +
                                       digest(images["system"]))
        if not old_digest.startswith("OKAY"):
            raise RuntimeError(f"old digest command failed: {old_digest}")
        old_reply = wire_flash_sock(old_sock, "system")
        old_sock.close()
        require_fail(old_reply, "digest withdrawn by a replacement manifest")
        verify_partition(disk, 2048, images["system"].read_bytes())
        removed = work / "removed.conf"
        removed.write_text(
            f"partition userdata {USERDATA_GUID} "
            f"{digest(images['userdata'])}\n")
        wire_manifest(port, removed, False)
        missing_sock = wire_stage_open(port, images["system"])
        missing_digest = wire_command_sock(missing_sock, "oem image-sha256 " +
                                           digest(images["system"]))
        if not missing_digest.startswith("OKAY"):
            raise RuntimeError(f"missing digest command failed: {missing_digest}")
        missing_reply = wire_flash_sock(missing_sock, "system")
        missing_sock.close()
        require_fail(missing_reply, "removed partition")
        verify_partition(disk, 2048, images["system"].read_bytes())
        wire_manifest(port, manifest, False)
        good_sock = wire_stage_open(port, images["system"])
        good_digest = wire_command_sock(good_sock, "oem image-sha256 " +
                                        digest(images["system"]))
        if not good_digest.startswith("OKAY"):
            raise RuntimeError(f"good digest command failed: {good_digest}")
        good_reply = wire_flash_sock(good_sock, "system")
        good_sock.close()
        if not good_reply.startswith("OKAY"):
            raise RuntimeError(
                f"new manifest did not authorize its digest: {good_reply}")
        verify_partition(disk, 2048, images["system"].read_bytes())
        sock = wire_open(port)
        wire_send(sock, "download:00010000")
        if not wire_recv(sock).startswith("DATA"):
            raise RuntimeError("segmented download was not accepted")
        wire_send(sock, b"x" * 4096)
        time.sleep(2.6)
        sock.settimeout(3)
        try:
            reply = wire_recv(sock)
        except RuntimeError as error:
            if "connection closed" not in str(error):
                raise
            reply = None
        except (ConnectionResetError, BrokenPipeError):
            reply = None
        if reply is not None and not reply.startswith("FAILdownload timeout"):
            raise RuntimeError(f"download budget reply was {reply!r}")
        if "0.4" not in fastboot(args, port, "getvar", "version", timeout=3):
            raise RuntimeError("listener was lost after a stalled download")
        sock.close()
        fastboot_done(args, port)
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def run_kernel_stage_timeout(args, work):
    disk = work / "kernel-stage.img"
    log = work / "kernel-stage.log"
    create_disk(disk)
    images = make_images(work)
    port = free_port()
    append = ("fastboot_bridge_stage_timeout_ms=1000 "
              "fastboot_tcp_session_timeout_ms=20000 "
              "fastboot_tcp_download_timeout_ms=10000 "
              "fastboot_tcp_staged_timeout_ms=10000")
    process = subprocess.Popen(
        qemu_command(args, disk, log, port, extra_append=append,
                     bridge_timeout=5000),
        stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT,
    )
    try:
        wait_ready(process, log)
        wait_listener(port)
        initial_install_sequence(args, port)

        active = wire_open(port)
        wire_send(active, f"download:{len(images['system'].read_bytes()):08x}")
        if not wire_recv(active).startswith("DATA"):
            raise RuntimeError("activity download was not accepted")
        data = images["system"].read_bytes()
        for start in range(0, len(data), 32768):
            wire_send(active, data[start:start + 32768])
            if start + 32768 < len(data):
                time.sleep(0.6)
        if not wire_recv(active).startswith("OKAY"):
            raise RuntimeError("download activity did not extend kernel staging")
        reply = wire_command_sock(active, "oem image-sha256 " +
                                  digest(images["system"]))
        if not reply.startswith("OKAY"):
            raise RuntimeError(f"activity digest failed: {reply}")
        reply = wire_flash_sock(active)
        if not reply.startswith("OKAY"):
            raise RuntimeError(f"activity-extended staging did not flash: {reply}")
        active.close()

        fastboot(args, port, "oem", "test-download-delay", "2500")
        pending = wire_stage_open(port, images["system"])
        reply = wire_command_sock(pending, "oem image-sha256 " +
                                  digest(images["system"]))
        if not reply.startswith("OKAY"):
            raise RuntimeError(f"pending-request digest failed: {reply}")
        reply = wire_flash_sock(pending)
        if not reply.startswith("OKAY"):
            raise RuntimeError(f"pending-deferred staging did not flash: {reply}")
        pending.close()

        idle = wire_stage_open(port, images["system"])
        time.sleep(1.3)
        reply = wire_command_sock(idle, "flash:system")
        require_fail(reply, "kernel idle staging expiry")
        idle.close()
        fastboot_done(args, port)
        print("fastboot kernel staging: activity extends, pending defers, idle expires")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def wire_fnv(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return f"{value:08x}"


class SplitProxy:
    def __init__(self, target_port):
        self.target_port = target_port
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(4)
        self.port = self.listener.getsockname()[1]
        self.stopped = False
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while not self.stopped:
            try:
                client, _ = self.listener.accept()
            except OSError:
                break
            threading.Thread(target=self._forward, args=(client,),
                             daemon=True).start()

    def _forward(self, client):
        server = None
        try:
            server = socket.create_connection(("127.0.0.1", self.target_port),
                                              timeout=5)
            threading.Thread(target=self._pump, args=(server, client),
                             daemon=True).start()
            while True:
                data = client.recv(65536)
                if not data:
                    break
                if data[:4] == b"FB01":
                    server.sendall(data)
                else:
                    server.sendall(data[:3])
                    time.sleep(0.05)
                    server.sendall(data[3:])
        except OSError:
            pass
        finally:
            # close() alone sends no FIN while _pump is blocked in recv().
            for sock in (client, server):
                if sock is not None:
                    try:
                        sock.shutdown(socket.SHUT_RDWR)
                    except OSError:
                        pass
                    try:
                        sock.close()
                    except OSError:
                        pass

    @staticmethod
    def _pump(source, dest):
        try:
            while True:
                data = source.recv(65536)
                if not data:
                    break
                dest.sendall(data)
        except OSError:
            pass

    def close(self):
        self.stopped = True
        try:
            self.listener.close()
        except OSError:
            pass


def run_usb_wire(args, work):
    image = work / "usb-wire.raw"
    image.write_bytes(pattern(64 << 10, 61))
    log = work / "usb-wire.log"
    port = free_port()
    accel = args.accel or os.environ.get("QEMU_ACCEL") or "tcg"
    cpu = args.cpu or os.environ.get("QEMU_CPU")
    if not cpu:
        cpu = "host" if accel == "kvm" else "cortex-a710"
    machine = args.machine or os.environ.get("QEMU_MACHINE") or \
        "virt,virtualization=off"
    append = ("loglevel=6 driver_selftest=fastboot-usb-wire "
              "install_mode=fastboot usb_gadget_functions=fastboot "
              "kernel_only_test poweroff_after_test")
    command = [
        args.qemu, "-machine", machine, "-accel", accel, "-cpu", cpu,
        "-m", "512", "-smp", "1", "-display", "none", "-no-reboot",
        "-device", "virtio-rng-pci",
        "-kernel", args.build / "kernel.kern",
        "-initrd", args.build / "test-initramfs.cpio",
        "-append", append,
        "-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{port}-:5554",
        "-device", "virtio-net-pci,netdev=net0",
        "-serial", f"file:{log}",
    ]
    process = subprocess.Popen(command, stdout=subprocess.DEVNULL,
                               stderr=subprocess.STDOUT)
    try:
        deadline = time.monotonic() + 180
        while time.monotonic() < deadline:
            if log.exists() and "fastboot USB relay listening" in \
                    log.read_text(errors="replace"):
                break
            if process.poll() is not None:
                raise RuntimeError("USB relay exited before listening:\n" +
                                   log.read_text(errors="replace")[-4000:])
            time.sleep(0.2)
        else:
            raise RuntimeError("USB relay did not start")
        if "aux" not in fastboot(args, port, "getvar", "product"):
            raise RuntimeError("USB relay product getvar failed")
        fastboot(args, port, "flash", "system", image)
        fastboot(args, port, "erase", "system")
        status = fastboot(args, port, "oem", "status")
        if "INFOinstall-state" not in status and "install-state" not in status:
            raise RuntimeError(f"USB relay INFO status missing: {status}")
        digest = getvar(args, port, "wire-digest")
        if digest != wire_fnv(image.read_bytes()):
            raise RuntimeError(f"USB relay digest {digest} mismatch")
        split = SplitProxy(port)
        try:
            sock = wire_open(split.port)
            wire_send(sock, "getvar:version")
            if "OKAY" not in wire_recv(sock):
                raise RuntimeError("split USB relay header was not parsed")
            sock.close()
        finally:
            split.close()
        fastboot(args, port, "oem", "wire-done")
        process.wait(timeout=60)
        text = log.read_text(errors="replace")
        require_clean_selftest_log(text, "USB relay selftest")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def run_usb_wire_daemon(args, work):
    disk = work / "usb-daemon.img"
    log = work / "usb-daemon.log"
    create_disk(disk)
    with disk.open("r+b") as image:
        image.seek(100352 * 512)
        image.write(pattern(128 * 512, 77))
    images = make_images(work)
    manifest = Path(__file__).resolve().parent.parent / \
        "tests/fastboot/install.conf"
    port = free_port()
    accel = args.accel or os.environ.get("QEMU_ACCEL") or "tcg"
    cpu = args.cpu or os.environ.get("QEMU_CPU")
    if not cpu:
        cpu = "host" if accel == "kvm" else "cortex-a710"
    machine = args.machine or os.environ.get("QEMU_MACHINE") or \
        "virt,virtualization=off"
    append = ("loglevel=6 rdinit=/bin/fastboot-selftest "
              "fastboot_selftest_mode=wire-daemon "
              "fastboot_test_authorization=1 install_mode=fastboot "
              "fastboot_active_slot=a fastboot_bridge_timeout_ms=5000")
    command = [
        args.qemu, "-machine", machine, "-accel", accel, "-cpu", cpu,
        "-m", "512", "-smp", "1", "-display", "none", "-no-reboot",
        "-device", "virtio-rng-pci",
        "-kernel", args.build / "kernel.kern",
        "-initrd", args.build / "test-initramfs.cpio",
        "-append", append,
        "-drive", f"file={disk},format=raw,if=virtio",
        "-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{port}-:5554",
        "-device", "virtio-net-pci,netdev=net0",
        "-serial", f"file:{log}",
    ]
    process = subprocess.Popen(command, stdout=subprocess.DEVNULL,
                               stderr=subprocess.STDOUT)
    proxy = None
    try:
        deadline = time.monotonic() + 180
        while time.monotonic() < deadline:
            if log.exists() and "fastboot USB relay listening" in \
                    log.read_text(errors="replace"):
                break
            if process.poll() is not None:
                raise RuntimeError("daemon USB relay exited before listening:\n" +
                                   log.read_text(errors="replace")[-4000:])
            time.sleep(0.2)
        else:
            raise RuntimeError("daemon USB relay did not start")
        proxy = SplitProxy(port)
        wire_manifest(proxy.port, manifest, False)
        fastboot(args, port, "flash", "system", images["sparse"])
        verify_partition(disk, 2048, images["system"].read_bytes())
        reply = wire_flash_image(proxy.port, "userdata", images["zstd"],
                                 digest(images["userdata"]))
        if not reply.startswith("OKAY"):
            raise RuntimeError(f"daemon zstd userdata flash failed: {reply}")
        verify_partition(disk, 51200, images["userdata"].read_bytes())
        reject = wire_stage_open(proxy.port, images["system"])
        wire_command_sock(reject, "oem image-sha256 " +
                          digest(images["holes_base"]))
        require_fail(wire_flash_sock(reject, "system"),
                     "USB daemon rejected digest")
        reject.close()
        verify_partition(disk, 2048, images["system"].read_bytes())
        aborted = wire_stage_open(proxy.port, images["userdata"])
        abort_reply = wire_command_sock(aborted, "oem test-abort")
        if not (abort_reply.startswith("OKAY") or
                (abort_reply.startswith("FAIL") and
                 "cancel" in abort_reply.lower())):
            raise RuntimeError(
                f"USB daemon abort reply was {abort_reply!r}")
        require_fail(wire_flash_sock(aborted, "userdata"),
                     "USB daemon aborted staging")
        aborted.close()
        verify_partition(disk, 51200, images["userdata"].read_bytes())
        wire_manifest(proxy.port, manifest, False)
        fastboot(args, port, "oem", "test-disconnect")
        time.sleep(0.5)
        fastboot(args, port, "erase", "small", expect=1)
        verify_partition(disk, 100352, pattern(128 * 512, 77))
        fastboot(args, port, "oem", "test-session-reset")
        wire_manifest(proxy.port, manifest, False)
        fastboot(args, port, "erase", "small")
        verify_partition_zero(disk, 100352, 128 * 512)
        try:
            fastboot(args, port, "oem", "test-disconnect-pending", timeout=5)
        except (RuntimeError, subprocess.TimeoutExpired):
            pass
        time.sleep(0.5)
        fastboot(args, port, "oem", "test-pending-disconnect", timeout=5)
        fastboot_done(args, port)
        process.wait(timeout=60)
        text = log.read_text(errors="replace")
        require_clean_selftest_log(text, "daemon USB relay selftest")
    finally:
        if proxy is not None:
            proxy.close()
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def port_refused(port, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            sock = socket.create_connection(("127.0.0.1", port), timeout=1)
        except OSError:
            return True
        sock.close()
        time.sleep(0.2)
    return False


def run_cleanup_fault(args, work, mode):
    disk = work / f"cleanup-{mode}.img"
    log = work / f"cleanup-{mode}.log"
    create_disk(disk)
    port = free_port()
    append = f"fastboot_{mode}_fail=1"
    process = subprocess.Popen(
        qemu_command(args, disk, log, port, extra_append=append),
        stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT,
    )
    try:
        wait_ready(process, log)
        wait_listener(port)
        initial_install_sequence(args, port, negative=False)
        if mode == "discard":
            sock = wire_stage_open(port, make_images(work)["system"])
            wire_send(sock, "getvar:version")
            sock.close()
        else:
            sock = wire_open(port)
            wire_send(sock, "download:00001000")
            if not wire_recv(sock).startswith("DATA"):
                raise RuntimeError("abort-fault download was not accepted")
            wire_send(sock, b"partial")
            sock.close()
        if not port_refused(port):
            raise RuntimeError(
                f"{mode} cleanup failure was not isolated: listener still "
                "accepted a connection")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def run_handshake_stress(args, work):
    disk = work / "handshake-stress.img"
    log = work / "handshake-stress.log"
    create_disk(disk)
    port = free_port()
    process = subprocess.Popen(
        qemu_command(args, disk, log, port),
        stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT,
    )
    completed = 0
    try:
        wait_ready(process, log)
        wait_listener(port)
        for _ in range(args.handshake_count):
            sock = wire_open(port)
            sock.close()
            completed += 1
        if completed != args.handshake_count:
            raise RuntimeError(
                f"handshake count mismatch: {completed}/"
                f"{args.handshake_count}")
        print(f"fastboot TCP handshakes: {completed}/{args.handshake_count}")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--qemu", default="qemu-system-aarch64")
    parser.add_argument("--fastboot", default="fastboot")
    parser.add_argument("--machine")
    parser.add_argument("--accel")
    parser.add_argument("--cpu")
    parser.add_argument("--skip-bridge-abi", action="store_true")
    parser.add_argument("--skip-abort", action="store_true")
    parser.add_argument("--skip-usb-wire", action="store_true")
    parser.add_argument("--usb-wire-only", action="store_true")
    parser.add_argument("--usb-wire-daemon-only", action="store_true")
    parser.add_argument("--cleanup-fault-only", action="store_true")
    parser.add_argument("--cleanup-fault-mode", choices=("discard", "abort"))
    parser.add_argument("--handshake-only", action="store_true")
    parser.add_argument("--uid0-claim-only", action="store_true")
    parser.add_argument("--unsupported-only", action="store_true")
    parser.add_argument("--kernel-stage-timeout-only", action="store_true")
    parser.add_argument("--selftest-log-probe", action="store_true")
    parser.add_argument("--handshake-count", type=int, default=100)
    args = parser.parse_args()
    if args.selftest_log_probe:
        selftest_log_probe()
        return
    if not args.build or not args.work:
        parser.error("--build and --work are required for QEMU tests")
    args.build = args.build.resolve()
    args.work.mkdir(parents=True, exist_ok=True)
    if args.usb_wire_only:
        run_usb_wire(args, args.work)
        return
    if args.usb_wire_daemon_only:
        run_usb_wire_daemon(args, args.work)
        return
    if args.cleanup_fault_only:
        for mode in ([args.cleanup_fault_mode]
                     if args.cleanup_fault_mode else ("discard", "abort")):
            run_cleanup_fault(args, args.work, mode)
        return
    if args.handshake_only:
        if args.handshake_count <= 0:
            raise RuntimeError("handshake count must be positive")
        run_handshake_stress(args, args.work)
        return
    for name in ("kernel.kern", "test-initramfs.cpio"):
        if not (args.build / name).is_file():
            raise RuntimeError(f"missing build artifact {args.build / name}")
    if args.uid0_claim_only:
        run_uid0_claim(args, args.work)
        return
    if args.unsupported_only:
        run_unsupported(args, args.work)
        return
    if args.kernel_stage_timeout_only:
        run_kernel_stage_timeout(args, args.work)
        return
    run_uid0_claim(args, args.work)
    disk = args.work / "disk.img"
    log = args.work / "serial.log"
    create_disk(disk)
    images = make_images(args.work)
    port = free_port()
    process = subprocess.Popen(
        qemu_command(args, disk, log, port), stdout=subprocess.DEVNULL,
        stderr=subprocess.STDOUT,
    )
    try:
        wait_ready(process, log)
        wait_listener(port)
        probe_disconnect(port)
        network_regressions(args, port)
        command_plan(args, images, port)
        try:
            process.wait(timeout=60)
        except subprocess.TimeoutExpired:
            raise RuntimeError("QEMU did not power off after oem done")
        text = log.read_text(errors="replace")
        if "fastboot-selftest: passed" not in text:
            raise RuntimeError(f"guest selftest did not pass:\n{text[-6000:]}")
        verify_partition(disk, 2048, images["system"].read_bytes())
        verify_partition(disk, 51200, images["large"].read_bytes())
        verify_partition_zero(disk, 100992, 128 * 512)
        verify_partition_zero(disk, 101120, 128 * 512)
        run_formal(args, args.work)
        if not args.skip_usb_wire:
            run_usb_wire(args, args.work)
            run_usb_wire_daemon(args, args.work)
        run_limits(args, args.work)
        run_kernel_stage_timeout(args, args.work)
        run_cleanup_fault(args, args.work, "discard")
        run_cleanup_fault(args, args.work, "abort")
        usb_result = ("USB model E2E skipped" if args.skip_usb_wire else
                      "USB model E2E verified")
        print("fastboot image transfer: sparse/compressed writes and formal "
              f"mode rejection, {usb_result}, budgets and staging expiry "
              "verified")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(f"FAIL: {error}", file=sys.stderr)
        traceback.print_exc()
        sys.exit(1)

#!/usr/bin/env python3
"""Boot a QEMU guest and drive its fastboot image writer from the host."""

import argparse
import hashlib
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time

GUEST_PORT = 5554
SYSTEM_GUID = "11111111-1111-1111-1111-111111111111"
USERDATA_GUID = "22222222-2222-2222-2222-222222222222"
SMALL_GUID = "33333333-3333-3333-3333-333333333333"
HOLES_GUID = "44444444-4444-4444-4444-444444444444"
DISK_SIZE = 128 << 20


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
    )
    must_run(["sfdisk", "--quiet", "--no-reread", "--wipe", "always",
              "--label", "gpt", path], input_data=table.encode())
    for number, guid in ((1, SYSTEM_GUID), (2, USERDATA_GUID),
                         (3, SMALL_GUID), (6, HOLES_GUID)):
        must_run(["sfdisk", "--quiet", "--no-reread", "--part-uuid", path,
                  str(number), guid])


def make_images(root):
    system = root / "system.raw"
    userdata = root / "userdata.raw"
    too_large = root / "too-large.raw"
    system.write_bytes(pattern(128 << 10, 3))
    userdata.write_bytes(pattern(64 << 10, 9))
    too_large.write_bytes(pattern(1 << 20, 17))
    sparse = root / "system.sparse"
    must_run(["img2simg", system, sparse, "4096"])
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
    return {
        "system": system, "userdata": userdata, "too_large": too_large,
        "sparse": sparse, "zstd": zstd, "lz4": lz4, "xz": xz,
        "malformed": malformed, "holes_base": holes_base,
        "holes_sparse": holes_sparse,
    }


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def free_port():
    sock = socket.socket()
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


def qemu_command(args, disk, log, port, formal=False):
    accel = args.accel or os.environ.get("QEMU_ACCEL") or "tcg"
    cpu = args.cpu or os.environ.get("QEMU_CPU")
    if not cpu:
        cpu = "host" if accel == "kvm" else "cortex-a710"
    machine = args.machine or os.environ.get("QEMU_MACHINE") or \
        "virt,virtualization=off"
    append = ("loglevel=6 rdinit=/bin/fastboot-selftest "
              "fastboot_loopback_test=1 install_mode=fastboot")
    if formal:
        append += " fastboot_selftest_mode=formal"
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
    return text


def getvar(args, port, name):
    text = fastboot(args, port, "getvar", name)
    for line in text.splitlines():
        if line.startswith(name + ":"):
            return line.split(":", 1)[1].strip()
    raise RuntimeError(f"missing getvar {name}: {text}")


def initial_install_sequence(args, port):
    manifest = Path(__file__).resolve().parent.parent / \
        "tests/fastboot/install.conf"

    if "aux" not in fastboot(args, port, "getvar", "product"):
        raise RuntimeError("product stayed unavailable across CLI sessions")
    fastboot(args, port, "oem", "install-commit", expect=1)
    if getvar(args, port, "install-committed") != "0":
        raise RuntimeError("failed install-commit changed the committed state")
    if int(getvar(args, port, "install-failed")) < 1:
        raise RuntimeError("install-failed did not count a rejected commit")
    if not getvar(args, port, "install-error"):
        raise RuntimeError("install-error did not retain the last failure")
    fastboot(args, port, "stage", manifest)
    fastboot(args, port, "oem", "install-manifest")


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
    fastboot(args, port, "flash", "holes", images["holes_base"])
    fastboot(args, port, "oem", "sha256", digest(images["holes_sparse"]))
    fastboot(args, port, "flash", "holes", images["holes_sparse"])
    for image, partition in ((images["sparse"], "system"),
                             (images["zstd"], "userdata")):
        fastboot(args, port, "oem", "sha256", digest(image))
        fastboot(args, port, "flash", partition, image)
    fastboot(args, port, "oem", "sha256", "00" * 32)
    fastboot(args, port, "flash", "system", images["sparse"], expect=1)
    fastboot(args, port, "oem", "sha256", digest(images["lz4"]))
    fastboot(args, port, "flash", "userdata", images["lz4"])
    fastboot(args, port, "erase", "small")
    fastboot(args, port, "oem", "sha256", digest(images["xz"]))
    fastboot(args, port, "flash", "userdata", images["xz"])
    fastboot(args, port, "flash", "persist", images["system"], expect=1)
    fastboot(args, port, "flash", "small", images["too_large"], expect=1)
    fastboot(args, port, "flash", "system", images["malformed"], expect=1)
    fastboot(args, port, "oem", "install-commit")
    if getvar(args, port, "install-state") != "committed" or \
            getvar(args, port, "install-committed") != "1":
        raise RuntimeError("getvar did not publish the committed state")
    if getvar(args, port, "install-error"):
        raise RuntimeError("install-error survived a successful commit")
    status = fastboot(args, port, "oem", "status")
    for line in ("install-state=committed", "install-committed=1",
                 "install-flashes=", "install-failed=", "install-error="):
        if line not in status:
            raise RuntimeError(f"oem status INFO missing {line!r}: {status}")
    fastboot(args, port, "oem", "done")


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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--qemu", default="qemu-system-aarch64")
    parser.add_argument("--fastboot", default="fastboot")
    parser.add_argument("--machine")
    parser.add_argument("--accel")
    parser.add_argument("--cpu")
    args = parser.parse_args()
    args.build = args.build.resolve()
    args.work.mkdir(parents=True, exist_ok=True)
    for name in ("kernel.kern", "test-initramfs.cpio"):
        if not (args.build / name).is_file():
            raise RuntimeError(f"missing build artifact {args.build / name}")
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
        probe_disconnect(port)
        command_plan(args, images, port)
        try:
            process.wait(timeout=60)
        except subprocess.TimeoutExpired:
            raise RuntimeError("QEMU did not power off after oem done")
        text = log.read_text(errors="replace")
        if "fastboot-selftest: passed" not in text:
            raise RuntimeError(f"guest selftest did not pass:\n{text[-6000:]}")
        verify_partition(disk, 2048, images["system"].read_bytes())
        verify_partition(disk, 51200, images["userdata"].read_bytes())
        run_formal(args, args.work)
        print("fastboot image transfer: sparse/compressed writes and formal "
              "mode rejection verified")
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
        sys.exit(1)

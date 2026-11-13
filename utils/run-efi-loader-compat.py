#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise a provenance-pinned embloader under the native EFI runtime.

The default binary must be built from embloader commit
37b951e2e2196b6890a5e140abffaed7e8e6d646 and have SHA-256
eb2c8421fd0a843ea1d5ff7572caf62550430e7a3389937f93a2edcef3d45ed2.
The tested build used host gcc-15/g++-15 and aarch64-linux-gnu-gcc 16.2:

  git -C <embloader> checkout 37b951e2e2196b6890a5e140abffaed7e8e6d646
  CC=gcc-15 CXX=g++-15 ARCH=aarch64 EMBLOADER_JOBS=16 \
    bash <embloader>/build.sh

The result is build/Build/embloader/RELEASE_GCC5/AARCH64/embloader.efi.
Use --embloader-source to verify the checkout HEAD and cleanliness too.
"""

import argparse
import hashlib
import os
from pathlib import Path
import select
import shutil
import subprocess
import sys
import tempfile
import time


TOP = Path(__file__).resolve().parent.parent
EMBLOADER_SOURCE_COMMIT = "37b951e2e2196b6890a5e140abffaed7e8e6d646"
EMBLOADER_SHA256 = "eb2c8421fd0a843ea1d5ff7572caf62550430e7a3389937f93a2edcef3d45ed2"


class Failure(RuntimeError):
    pass


class Console:
    def __init__(self, process, log):
        self.process = process
        self.log = log
        self.pending = bytearray()
        self.full = bytearray()

    def receive(self, marker, timeout=180):
        needle = marker.encode()
        deadline = time.monotonic() + timeout
        while needle not in self.pending:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise Failure(f"timed out waiting for {marker!r}")
            if self.process.poll() is not None:
                data = self.process.stdout.read()
                if data:
                    self._append(data)
            if needle in self.pending:
                break
            if not select.select([self.process.stdout], [], [], min(remaining, 1))[0]:
                continue
            data = os.read(self.process.stdout.fileno(), 65536)
            if not data:
                if self.process.poll() is not None:
                    raise Failure(f"QEMU exited before {marker!r}")
                continue
            self._append(data)
        offset = self.pending.index(needle) + len(needle)
        self.pending = self.pending[offset:]
        self._check_fatal()

    def _append(self, data):
        self.log.write(data)
        self.full.extend(data)
        self.pending.extend(data)

    def _check_fatal(self):
        for marker in (b"PANIC:", b"Unhandled CPU Exception", b"[ERROR]"):
            if marker in self.full:
                raise Failure(f"guest reported {marker.decode()}")

    def send(self, command):
        self.process.stdin.write(command.encode() + b"\n")
        self.process.stdin.flush()


def require_file(path, option):
    if not path.is_file():
        raise Failure(f"{option} is not a file: {path}")
    return path


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def valid_hex(value, length, option):
    text = value.lower()
    if len(text) != length or any(c not in "0123456789abcdef" for c in text):
        raise Failure(f"{option} must be {length} hexadecimal characters: {value}")
    return text


def verify_embloader(args, output):
    expected_sha = valid_hex(
        args.expected_embloader_sha256, 64, "--expected-embloader-sha256")
    expected_commit = valid_hex(
        args.expected_embloader_commit, 40, "--expected-embloader-commit")
    actual_sha = sha256_file(args.embloader)
    if actual_sha != expected_sha:
        raise Failure(
            f"embloader SHA256 mismatch: expected {expected_sha}, got {actual_sha}; "
            f"rebuild {args.embloader} from {expected_commit}")

    source_verified = False
    if args.embloader_source:
        source = args.embloader_source.resolve()
        if not (source / ".git").exists():
            raise Failure(f"--embloader-source is not a git checkout: {source}")
        head = subprocess.check_output(
            ["git", "-C", str(source), "rev-parse", "HEAD"], text=True
        ).strip().lower()
        if head != expected_commit:
            raise Failure(
                f"embloader source HEAD mismatch: expected {expected_commit}, got {head}")
        dirty = subprocess.check_output(
            ["git", "-C", str(source), "status", "--porcelain"], text=True
        ).strip()
        if dirty:
            raise Failure(f"embloader source tree is dirty: {source}")
        source_verified = True

    override = (
        expected_sha != EMBLOADER_SHA256 or
        expected_commit != EMBLOADER_SOURCE_COMMIT
    )
    provenance = (
        f"source_commit={expected_commit}\n"
        f"expected_sha256={expected_sha}\n"
        f"actual_sha256={actual_sha}\n"
        f"source_verified={'yes' if source_verified else 'no'}\n"
        f"override={'yes' if override else 'no'}\n"
        f"rebuild=git -C <embloader> checkout {expected_commit}; "
        "CC=gcc-15 CXX=g++-15 ARCH=aarch64 bash build.sh\n"
    )
    (output / "embloader-provenance.txt").write_text(provenance)
    if override:
        print(
            "WARNING: embloader provenance override: "
            f"commit={expected_commit} sha256={expected_sha}", flush=True,
        )
    print(
        "embloader provenance: "
        f"commit={expected_commit} sha256={actual_sha} "
        f"source_verified={'yes' if source_verified else 'no'}", flush=True,
    )


def qemu_setup(qemu, firmware, variables, output):
    accel = subprocess.check_output(
        ["bash", str(TOP / "utils/qemu-accel.sh"), qemu], text=True
    ).strip()
    cpu = "host" if accel == "kvm" else "cortex-a710"
    args = [
        qemu,
        "-machine", "virt,virtualization=off,acpi=on,gic-version=2",
        "-accel", accel,
        "-cpu", cpu,
        "-smp", "2",
        "-m", "1024M",
        "-display", "none",
        "-monitor", "none",
        "-nic", "none",
        "-no-reboot",
        "-device", "virtio-rng-pci",
        "-device", "virtio-gpu-pci,xres=320,yres=240",
        "-drive", f"if=pflash,format=raw,unit=0,file={firmware},readonly=on",
        "-drive", f"if=pflash,format=raw,unit=1,file={variables}",
    ]
    with (output / "dumpdtb.log").open("wb") as log:
        subprocess.run(
            args + ["-serial", "none", "-machine", f"dumpdtb={output / 'dtb.dtb'}"],
            stdout=log, stderr=log, check=True,
        )
    subprocess.run(
        ["dtc", "-I", "dtb", "-O", "dtb", "-o", str(output / "dtb.dtb"),
         str(output / "dtb.dtb")],
        check=True,
    )
    return args + ["-serial", "stdio"]


def extract_initramfs(archive, root):
    root.mkdir()
    with archive.open("rb") as source:
        subprocess.run(
            ["cpio", "-idmu", "--quiet", "--no-absolute-filenames"],
            cwd=root, stdin=source, check=True,
        )


def install(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)
    destination.chmod(0o755)


def pack_initramfs(root, output):
    with output.open("wb") as target:
        subprocess.run(
            ["sh", "-c", "find . -mindepth 1 -print0 | sort -z | "
             "cpio --null -o -H newc --quiet"],
            cwd=root, stdout=target, check=True,
        )


def stage(label, output, kernel, initramfs, embloader, files, configs,
          firmware, variables):
    directory = output / label
    root = directory / "root"
    esp = directory / "esp"
    directory.mkdir(parents=True)
    shutil.copyfile(variables, directory / "vars.fd")
    args = qemu_setup(
        os.environ.get("QEMU", "qemu-system-aarch64"),
        firmware, directory / "vars.fd", directory,
    )
    extract_initramfs(initramfs, root)
    install(embloader, root / "efi/embloader.efi")
    for source, destination in files:
        install(source, root / destination)
    for destination, content in configs.items():
        path = root / destination
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content)
    (root / "linux").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(directory / "dtb.dtb", root / "linux/virt.dtb")
    (esp / "EFI/BOOT").mkdir(parents=True)
    pack_initramfs(root, esp / "initramfs.cpio")
    shutil.copyfile(kernel, esp / "EFI/BOOT/BOOTAA64.EFI")
    shutil.copyfile(directory / "dtb.dtb", esp / "dtb.dtb")
    (esp / "cmdline.txt").write_text(
        "loglevel=6 rdinit=/bin/sh usb_gadget_functions=adb\n"
    )
    args += [
        "-drive", f"file=fat:rw:{esp},format=raw,media=disk",
    ]
    return directory, args


def run_qemu(label, args, output, action, linux=False):
    log_path = output / label / "serial.log"
    (output / label / "qemu-argv.txt").write_text("\n".join(args) + "\n")
    with log_path.open("wb", buffering=0) as log:
        process = subprocess.Popen(
            args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, bufsize=0,
        )
        console = Console(process, log)
        try:
            action(console)
            if linux:
                if process.wait(timeout=30) != 0:
                    raise Failure("QEMU did not exit cleanly after Linux poweroff")
            else:
                process.terminate()
                try:
                    process.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=10)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=10)
            process.stdin.close()
            process.stdout.close()
    return log_path


def test_chainload(output, kernel, initramfs, embloader, hello,
                   firmware, variables):
    config = """menu:
  type: text
  timeout: 30
  default: chainload
  title: loader compatibility
loaders:
  chainload:
    title: Chainload test application
    type: efi
    path: /efi/HelloWorld.efi
"""
    _directory, args = stage(
        "chainload", output, kernel, initramfs, embloader,
        [(hello, "efi/HelloWorld.efi")],
        {"embloader/config.static.yaml": config},
        firmware, variables,
    )

    def action(console):
        console.receive("init: starting /bin/sh")
        time.sleep(0.5)
        console.send("efi run /efi/embloader.efi")
        console.receive("Loaded config file config.static.yaml")
        console.receive("Select an option (1-1)")
        console.send("1")
        console.receive("Launching EFI application from")
        console.receive("UEFI Hello World!")
        console.receive("Press any key to continue...")

    return run_qemu("chainload", args, output, action)


def test_linux(output, kernel, initramfs, embloader, linux_image,
               linux_initramfs, firmware, variables):
    loader_conf = "default compat.conf\ntimeout 30\n"
    entry = """title Compat Linux
version loader-compat
sort-key compat
linux /linux/Image
initrd /linux/initramfs.cpio
devicetree /linux/virt.dtb
options acpi=off console=ttyAMA0 rdinit=/init
"""
    _directory, args = stage(
        "linux", output, kernel, initramfs, embloader,
        [(linux_image, "linux/Image"),
         (linux_initramfs, "linux/initramfs.cpio")],
        {"embloader/config.static.yaml": "menu:\n  timeout: 0\n",
         "loader/loader.conf": loader_conf,
         "loader/entries/compat.conf": entry},
        firmware, variables,
    )

    def action(console):
        console.receive("init: starting /bin/sh")
        time.sleep(0.5)
        console.send("efi run /efi/embloader.efi")
        console.receive("loaded systemd-boot menu from current device")
        console.receive("booting Compat Linux (compat)")
        console.receive("linux_load_kernel: loaded kernel /linux/Image")
        console.receive("linux_load_initramfs: loaded initramfs")
        console.receive("ExitBootServices")
        console.receive("Booting Linux on physical CPU")
        console.receive("EFI Linux shell ready", 120)
        time.sleep(0.5)
        console.send("printf 'EMBLOADER-LINUX-ARCH-%s\\n' \"$(uname -m)\"; poweroff -f")
        console.receive("EMBLOADER-LINUX-ARCH-aarch64")

    return run_qemu("linux", args, output, action, linux=True)


def parse_args():
    build = Path(os.environ.get("O", TOP / "build-agent2")).resolve()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path,
                        default=Path(os.environ.get("EFI_TEST_KERNEL", build / "kernel.kern")))
    parser.add_argument("--initramfs", type=Path,
                        default=Path(os.environ.get(
                            "EFI_TEST_INITRD", build / "test-initramfs.cpio")))
    parser.add_argument("--embloader", type=Path,
                        default=Path(os.environ.get(
                            "EMBLOADER_EFI", build / "embloader.efi")))
    parser.add_argument("--embloader-source", type=Path,
                        default=(Path(os.environ["EMBLOADER_SOURCE"])
                                 if os.environ.get("EMBLOADER_SOURCE") else None),
                        help="optional embloader git checkout to verify")
    parser.add_argument("--expected-embloader-commit",
                        default=EMBLOADER_SOURCE_COMMIT)
    parser.add_argument("--expected-embloader-sha256",
                        default=EMBLOADER_SHA256)
    parser.add_argument("--hello", type=Path,
                        default=Path(os.environ.get(
                            "EFI_TEST_HELLO",
                            build / "edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi")))
    parser.add_argument("--linux-image", type=Path,
                        default=Path(os.environ.get(
                            "EFI_TEST_LINUX_IMAGE",
                            build / "linux-efi-build/arch/arm64/boot/Image")))
    parser.add_argument("--linux-initramfs", type=Path,
                        default=Path(os.environ.get(
                            "EFI_TEST_LINUX_INITRD", build / "linux-efi-initramfs.cpio")))
    parser.add_argument("--firmware", type=Path,
                        default=Path(os.environ.get("UEFI_CODE", "/usr/share/AAVMF/AAVMF_CODE.fd")))
    parser.add_argument("--variables", type=Path,
                        default=Path(os.environ.get("UEFI_VARS", "/usr/share/AAVMF/AAVMF_VARS.fd")))
    parser.add_argument("--output", type=Path, default=build,
                        help="parent directory for the run logs")
    parser.add_argument("--require-kvm", action="store_true",
                        help="reject a run that falls back to TCG")
    return parser.parse_args()


def main():
    args = parse_args()
    output = None
    try:
        required = {
            "--kernel": args.kernel,
            "--initramfs": args.initramfs,
            "--embloader": args.embloader,
            "--hello": args.hello,
            "--linux-image": args.linux_image,
            "--linux-initramfs": args.linux_initramfs,
            "--firmware": args.firmware,
            "--variables": args.variables,
        }
        for option, path in required.items():
            require_file(path, option)
        if args.require_kvm:
            accel = subprocess.check_output(
                ["bash", str(TOP / "utils/qemu-accel.sh"),
                 os.environ.get("QEMU", "qemu-system-aarch64")], text=True,
            ).strip()
            if accel != "kvm":
                raise Failure(f"--require-kvm selected, but QEMU uses {accel}")
        args.output.mkdir(parents=True, exist_ok=True)
        output = Path(tempfile.mkdtemp(prefix="efi-loader-compat.", dir=args.output))
        print(f"logs: {output}", flush=True)
        verify_embloader(args, output)
        first = test_chainload(
            output, args.kernel, args.initramfs, args.embloader, args.hello,
            args.firmware, args.variables,
        )
        print(f"PASS: embloader menu and EFI chainload ({first})", flush=True)
        second = test_linux(
            output, args.kernel, args.initramfs, args.embloader,
            args.linux_image, args.linux_initramfs, args.firmware, args.variables,
        )
        print(f"PASS: embloader systemd-boot entry loaded Linux ({second})", flush=True)
    except (Failure, OSError, subprocess.SubprocessError) as error:
        logs = sorted(output.glob("*/serial.log")) if output else []
        for path in logs:
            print(f"\n--- {path} (tail) ---", file=sys.stderr)
            with path.open("rb") as stream:
                lines = stream.read().splitlines()[-40:]
            for line in lines:
                print(line.decode(errors="replace"), file=sys.stderr)
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

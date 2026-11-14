#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise the unmodified EDK II Shell under the native EFI runtime.

The binary is built by utils/build-efi-shell.sh from the EDK2 checkout
pinned by --shell-source (default /home/bigfoot/code/edk2).  Its SHA-256
is pinned by --expected-shell-sha256, so an accidental rebuild or a
modified Shell.efi fails before QEMU starts.

An unmodified startup script runs the six commands listed by the
compatibility plan: ls, map, dmpstore, mode, ver and load.  Each run checks
the real program's console output and its successful EFI image status.
"""

import argparse
import hashlib
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time


TOP = Path(__file__).resolve().parent.parent
SHELL_SOURCE_COMMIT = "d46aa46c8361194521391aa581593e556c707c6e"
SHELL_SHA256 = "276cb79d1410eb2bcd655ac050bb345959d92ff804c95a56a1843a337939b8bb"


class Failure(RuntimeError):
    pass


class Console:
    def __init__(self, process, log):
        self.process = process
        self.log = log
        self.pending = bytearray()
        self.full = bytearray()

    def receive(self, marker, timeout=240):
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


def verify_shell(args, output):
    expected_sha = valid_hex(
        args.expected_shell_sha256, 64, "--expected-shell-sha256")
    expected_commit = valid_hex(
        args.expected_shell_commit, 40, "--expected-shell-commit")
    actual_sha = sha256_file(args.shell)
    if actual_sha != expected_sha:
        raise Failure(
            f"Shell.efi SHA256 mismatch: expected {expected_sha}, got "
            f"{actual_sha}; rebuild {args.shell} from {expected_commit}")

    source_verified = False
    if args.shell_source:
        source = args.shell_source.resolve()
        if not (source / ".git").exists():
            raise Failure(f"--shell-source is not a git checkout: {source}")
        head = subprocess.check_output(
            ["git", "-C", str(source), "rev-parse", "HEAD"], text=True
        ).strip().lower()
        if head != expected_commit:
            raise Failure(
                f"EDK2 source HEAD mismatch: expected {expected_commit}, got {head}")
        dirty = subprocess.check_output(
            ["git", "-C", str(source), "status", "--porcelain", "--",
             "ShellPkg"], text=True
        ).strip()
        if dirty:
            raise Failure(f"EDK2 ShellPkg is dirty: {source}")
        source_verified = True

    override = (
        expected_sha != SHELL_SHA256 or
        expected_commit != SHELL_SOURCE_COMMIT
    )
    provenance = (
        f"source_commit={expected_commit}\n"
        f"expected_sha256={expected_sha}\n"
        f"actual_sha256={actual_sha}\n"
        f"source_verified={'yes' if source_verified else 'no'}\n"
        f"override={'yes' if override else 'no'}\n"
        f"rebuild=O=<build> bash utils/build-efi-shell.sh\n"
    )
    (output / "shell-provenance.txt").write_text(provenance)
    if override:
        print(
            "WARNING: Shell provenance override: "
            f"commit={expected_commit} sha256={expected_sha}", flush=True,
        )
    print(
        "Shell provenance: "
        f"commit={expected_commit} sha256={actual_sha} "
        f"source_verified={'yes' if source_verified else 'no'}", flush=True,
    )


def qemu_setup(qemu, firmware, variables, output, cpus):
    accel = subprocess.check_output(
        ["bash", str(TOP / "utils/qemu-accel.sh"), qemu], text=True
    ).strip()
    cpu = "host" if accel == "kvm" else "cortex-a710"
    args = [
        qemu,
        "-machine", "virt,virtualization=off,acpi=on,gic-version=2",
        "-accel", accel,
        "-cpu", cpu,
        "-smp", str(cpus),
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


STARTUP_SCRIPT = """\
echo EFI-SHELL-COMPAT-BEGIN
ls fs0:\\efi
map
dmpstore
mode
ver
load fs0:\\efi\\shell-load-driver.efi
echo EFI-SHELL-COMPAT-END
exit
"""

STARTUP_COMMANDS = tuple(line.strip() for line in STARTUP_SCRIPT.strip().splitlines())

SHELL_PROMPT = re.compile(r"^Shell>\s*(\S.*)$")


def compile_patterns(*expressions):
    return tuple(re.compile(expression, re.S) for expression in expressions)


REQUIRED_OUTPUT = {
    "echo EFI-SHELL-COMPAT-BEGIN": compile_patterns(
        r"EFI-SHELL-COMPAT-BEGIN"),
    "ls fs0:\\efi": compile_patterns(
        r"Directory of:", r"shell-load-driver\.efi"),
    "map": compile_patterns(r"Mapping table", r"FS0:"),
    "dmpstore": compile_patterns(
        r"dmpstore:\s*(?:No matching variables found.*?Guid\s+[0-9A-Fa-f-]{36}"
        r"|Variable\s+\S+.*?DataSize)"),
    "mode": compile_patterns(
        r"Available modes for console output device\.", r"\bCol\b", r"\bRow\b"),
    "ver": compile_patterns(
        r"UEFI Interactive Shell v", r"EDK II", r"UEFI v"),
    "load fs0:\\efi\\shell-load-driver.efi": compile_patterns(
        r"Image '", r"loaded at", r"Success"),
    "echo EFI-SHELL-COMPAT-END": compile_patterns(
        r"EFI-SHELL-COMPAT-END"),
    "exit": compile_patterns(r"EFI_STATUS=0x0000000000000000"),
}

LEGACY_MARKERS = (
    b"EFI-SHELL-COMPAT-BEGIN", b"Directory of:", b"Mapping table",
    b"dmpstore", b"Available modes for console output device", b"UEFI v",
    b"EFI-SHELL-COMPAT-END", b"EFI_STATUS=0x0000000000000000",
)

FAKE_SHELL_OUTPUT = """\
UEFI Interactive Shell v2.2
EDK II
UEFI v2.100 (AuxiliaryOS, 0x00000001)
Mapping table
      FS0: Alias(s):HD1b:;BLK1:
Shell> echo EFI-SHELL-COMPAT-BEGIN
EFI-SHELL-COMPAT-BEGIN
Shell> ls fs0:\\efi
Directory of: fs0:\\efi\\
11/14/2026  12:57  8,192  shell-load-driver.efi
Shell> map
Mapping table
      FS0: Alias(s):HD1b:;BLK1:
Shell> dmpstore
Shell> mode
Available modes for console output device.
  Col    80 Row    25  *
Shell> ver
Shell> load fs0:\\efi\\shell-load-driver.efi
Image 'fs0:\\EFI\\shell-load-driver.efi' loaded at 7E311000 - Success
Shell> echo EFI-SHELL-COMPAT-END
EFI-SHELL-COMPAT-END
Shell> exit
EFI_STATUS=0x0000000000000000
""".encode()


def strip_console(data):
    text = re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]", b"", data)
    return text.replace(b"\r\n", b"\n").replace(b"\r", b"\n").decode(errors="replace")


def shell_segments(text):
    segments = []
    command = None
    body = []
    for line in text.splitlines():
        match = SHELL_PROMPT.match(line)
        if match:
            if command is not None:
                segments.append((command, "\n".join(body)))
            command = match.group(1).strip()
            body = []
        elif command is not None:
            body.append(line)
    if command is not None:
        segments.append((command, "\n".join(body)))
    return segments


def validate_shell_output(data, log_path="<serial>"):
    segments = [
        (command, body) for command, body in shell_segments(strip_console(data))
        if command in STARTUP_COMMANDS
    ]
    actual = [command for command, _ in segments]
    if actual != list(STARTUP_COMMANDS):
        raise Failure(
            f"{log_path}: unexpected Shell command sequence {actual!r}; "
            f"expected {list(STARTUP_COMMANDS)!r}")
    problems = []
    for command, body in segments:
        for pattern in REQUIRED_OUTPUT[command]:
            if not pattern.search(body):
                problems.append(f"{command!r} missing {pattern.pattern!r}")
    if problems:
        raise Failure(f"{log_path}: invalid Shell output: " + "; ".join(problems))


def self_test():
    for marker in LEGACY_MARKERS:
        if marker not in FAKE_SHELL_OUTPUT:
            raise Failure(f"self-test fixture lost legacy marker {marker!r}")
    if b"Image '" not in FAKE_SHELL_OUTPUT or b"loaded at" not in FAKE_SHELL_OUTPUT:
        raise Failure("self-test fixture lost legacy load markers")
    print("OLD_ASSERTION_PASS: fake output satisfies legacy full-text markers")
    try:
        validate_shell_output(FAKE_SHELL_OUTPUT, "<fake>")
    except Failure as error:
        print(f"NEW_ASSERTION_RED: {error}")
    else:
        raise Failure("validator accepted spoofed dmpstore/ver output")
    real = FAKE_SHELL_OUTPUT.replace(
        b"Shell> dmpstore\n",
        b"Shell> dmpstore\ndmpstore: No matching variables found. "
        b"Guid 8BE4DF61-93CA-11D2-AA0D-00E098032B8C\n",
    ).replace(
        b"Shell> ver\n",
        b"Shell> ver\nUEFI Interactive Shell v2.2\nEDK II\n"
        b"UEFI v2.100 (AuxiliaryOS, 0x00000001)\n",
    )
    validate_shell_output(real, "<synthetic-real>")
    print("NEW_ASSERTION_PASS: validator accepts command-bound output")
    return 0


def stage(label, output, kernel, initramfs, shell, driver, firmware,
          variables, cpus, loglevel):
    directory = output / label
    root = directory / "root"
    esp = directory / "esp"
    directory.mkdir(parents=True)
    shutil.copyfile(variables, directory / "vars.fd")
    args = qemu_setup(
        os.environ.get("QEMU", "qemu-system-aarch64"),
        firmware, directory / "vars.fd", directory, cpus,
    )
    extract_initramfs(initramfs, root)
    install(shell, root / "efi/Shell.efi")
    install(driver, root / "efi/shell-load-driver.efi")
    (root / "efi/startup.nsh").write_text(STARTUP_SCRIPT)
    (root / "linux").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(directory / "dtb.dtb", root / "linux/virt.dtb")
    (esp / "EFI/BOOT").mkdir(parents=True)
    pack_initramfs(root, esp / "initramfs.cpio")
    shutil.copyfile(kernel, esp / "EFI/BOOT/BOOTAA64.EFI")
    shutil.copyfile(directory / "dtb.dtb", esp / "dtb.dtb")
    install(driver, esp / "EFI/shell-load-driver.efi")
    (esp / "cmdline.txt").write_text(
        f"loglevel={loglevel} rdinit=/bin/sh usb_gadget_functions=adb\n"
    )
    args += [
        "-drive", f"file=fat:rw:{esp},format=raw,media=disk",
    ]
    (directory / "qemu-argv.txt").write_text("\n".join(args) + "\n")
    return directory, args


def run_qemu(label, args, output):
    log_path = output / label / "serial.log"
    with log_path.open("wb", buffering=0) as log:
        process = subprocess.Popen(
            args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, bufsize=0,
        )
        console = Console(process, log)
        try:
            console.receive("init: starting /bin/sh")
            time.sleep(0.5)
            console.send("efi run /efi/Shell.efi -exit")
            console.receive("EFI-SHELL-COMPAT-BEGIN")
            console.receive("Directory of:")
            console.receive("Mapping table")
            console.receive("EFI-SHELL-COMPAT-END")
            console.receive("EFI_STATUS=0x0000000000000000", 60)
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
    validate_shell_output(log_path.read_bytes(), str(log_path))
    return log_path


def parse_args():
    build = Path(os.environ.get("O", TOP / "build-agent2")).resolve()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", type=Path,
                        default=Path(os.environ.get("EFI_TEST_KERNEL", build / "kernel.kern")))
    parser.add_argument("--initramfs", type=Path,
                        default=Path(os.environ.get(
                            "EFI_TEST_INITRD", build / "test-initramfs.cpio")))
    parser.add_argument("--shell", type=Path,
                        default=Path(os.environ.get(
                            "SHELL_EFI", build / "shell.efi")))
    parser.add_argument("--shell-source", type=Path,
                        default=(Path(os.environ["SHELL_SOURCE"])
                                 if os.environ.get("SHELL_SOURCE") else None),
                        help="optional EDK2 git checkout to verify")
    parser.add_argument("--expected-shell-commit",
                        default=SHELL_SOURCE_COMMIT)
    parser.add_argument("--expected-shell-sha256",
                        default=SHELL_SHA256)
    parser.add_argument("--driver", type=Path,
                        default=Path(os.environ.get(
                            "EFI_TEST_DRIVER",
                            build / "utils/efi-fixtures/shell-load-driver.efi")))
    parser.add_argument("--firmware", type=Path,
                        default=Path(os.environ.get("UEFI_CODE", "/usr/share/AAVMF/AAVMF_CODE.fd")))
    parser.add_argument("--variables", type=Path,
                        default=Path(os.environ.get("UEFI_VARS", "/usr/share/AAVMF/AAVMF_VARS.fd")))
    parser.add_argument("--output", type=Path, default=build,
                        help="parent directory for the run logs")
    parser.add_argument("--loglevel", type=int, default=6)
    parser.add_argument("--require-kvm", action="store_true",
                        help="reject a run that falls back to TCG")
    parser.add_argument("--self-test", action="store_true",
                        help="prove a spoofed log fools legacy markers but not the validator")
    return parser.parse_args()


def main():
    args = parse_args()
    if args.self_test:
        return self_test()
    output = None
    try:
        required = {
            "--kernel": args.kernel,
            "--initramfs": args.initramfs,
            "--shell": args.shell,
            "--driver": args.driver,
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
        output = Path(tempfile.mkdtemp(prefix="efi-shell-compat.", dir=args.output))
        print(f"logs: {output}", flush=True)
        verify_shell(args, output)
        for cpus in (1, 4):
            label = f"shell-smp{cpus}"
            _directory, machine_args = stage(
                label, output, args.kernel, args.initramfs, args.shell,
                args.driver, args.firmware, args.variables, cpus, args.loglevel,
            )
            log = run_qemu(label, machine_args, output)
            print(f"PASS: EFI Shell commands ({cpus} vCPU, {log})", flush=True)
    except (Failure, OSError, subprocess.SubprocessError) as error:
        logs = sorted(output.glob("*/serial.log")) if output else []
        for path in logs:
            print(f"\n--- {path} (tail) ---", file=sys.stderr)
            with path.open("rb") as stream:
                lines = stream.read().splitlines()[-60:]
            for line in lines:
                print(line.decode(errors="replace"), file=sys.stderr)
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

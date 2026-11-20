#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Run unmodified upstream GRUB through the native EFI runtime on QEMU."""

import argparse
import hashlib
import os
from pathlib import Path
import platform
import select
import shutil
import struct
import subprocess
import sys
import time
from qemu_env import capture_guest_cpu, default_guest_cpu


TOP = Path(__file__).resolve().parent.parent
REQUESTED_CPU = capture_guest_cpu()
GRUB_SOURCE_TAG = "grub-2.14-rc1"
GRUB_SOURCE_COMMIT = "280715ec63a3424f5cf1289302cb4ab4e98768f4"
GNULIB_COMMIT = "9f48fb992a3d7e96610c4ce8be969cff2d61a01b"
LINUX_SOURCE_COMMIT = "2b03881f374e95d7e868c24bfc9dbba90608da4c"
EDK2_COMMIT = "d46aa46c8361194521391aa581593e556c707c6e"
BUSYBOX_SHA256 = "cec9c93c2644b8d0b0f9fb3cfec1eb4fe7937cb77893e4dcbf53e3a0195ec7e9"
HELLOWORLD_INPUTS = TOP / "utils/efi-fixtures/hello-world-inputs.sha256"
EDK2_INPUTS = TOP / "utils/efi-fixtures/edk2-hello-world-inputs.sha256"
LINUX_INITRD_MARKER = "GRUB_LINUX_INITRD_BOOTED"
LINUX_INITRD_STATUS = "GRUB_LINUX_INITRD_EXIT=0"
LINUX_INITRD_COMMAND = (
    "printf 'GRUB_%s\\n' LINUX_INITRD_BOOTED; rc=$?; "
    "printf 'GRUB_%s=%d\\n' LINUX_INITRD_EXIT \"$rc\"")
MENU_CONFIG = """\
terminal_input console
terminal_output console
set timeout=2
set default=grub-compat
menuentry 'GRUB-COMPAT-MENU' --id=grub-compat {
    lsefi
    videoinfo
    search --no-floppy --file --set=root /EFI/BOOT/BOOTAA64.EFI
    echo GRUB_COMPAT_MENU_SELECTED
    echo GRUB_COMPAT_DISK=$root
    ls
    if ls ($root)/EFI/BOOT; then
        echo GRUB_COMPAT_BLOCKIO_SFS_OK
    else
        echo GRUB_COMPAT_BLOCKIO_SFS_FAIL
        halt
    fi
    load_env -f ($root)/EFI/BOOT/grubenv grub_compat_value
    set grub_compat_value=roundtrip
    export grub_compat_value
    save_env -f ($root)/EFI/BOOT/grubenv grub_compat_value
    unset grub_compat_value
    load_env -f ($root)/EFI/BOOT/grubenv grub_compat_value
    if [ "$grub_compat_value" = roundtrip ]; then
        echo GRUB_COMPAT_ENV_ROUNDTRIP_OK
    else
        echo GRUB_COMPAT_ENV_ROUNDTRIP_FAIL
        halt
    fi
    echo GRUB_COMPAT_CHAINLOADER
    chainloader ($root)/EFI/BOOT/CHAIN.EFI
    boot
    echo GRUB_COMPAT_CHAIN_RETURNED
    linux ($root)/EFI/BOOT/Image earlycon=pl011,0x9000000 console=ttyAMA0 loglevel=6 efi=debug rdinit=/init usb_gadget_functions=adb
    initrd ($root)/EFI/BOOT/initramfs.cpio
    echo GRUB_COMPAT_LINUX_INITRD_STAGED
    boot
}
"""


class Failure(RuntimeError):
    pass


def find_line_after(data, marker, offset=0):
    if isinstance(marker, str):
        marker = marker.encode()
    if offset and data[offset - 1:offset] != b"\n":
        newline = data.find(b"\n", offset)
        if newline < 0:
            return -1, -1
        offset = newline + 1
    while offset < len(data):
        end = data.find(b"\n", offset)
        if end < 0:
            return -1, -1
        line = data[offset:end]
        if line.endswith(b"\r"):
            line = line[:-1]
        if line == marker:
            return offset, end + 1
        offset = end + 1
    return -1, -1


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
                    self.append(data)
                if needle not in self.pending:
                    raise Failure(f"QEMU exited before {marker!r}")
                break
            if not select.select([self.process.stdout], [], [], min(remaining, 1))[0]:
                continue
            data = os.read(self.process.stdout.fileno(), 65536)
            if not data:
                continue
            self.append(data)
        offset = self.pending.index(needle) + len(needle)
        self.pending = self.pending[offset:]

    def receive_line(self, marker, timeout=180, after=0):
        needle = marker.encode()
        deadline = time.monotonic() + timeout

        def pending_line():
            pending_start = len(self.full) - len(self.pending)
            return find_line_after(
                self.pending, needle, max(0, after - pending_start))

        start, end = pending_line()
        while start < 0:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise Failure(f"timed out waiting for line {marker!r}")
            if self.process.poll() is not None:
                data = self.process.stdout.read()
                if data:
                    self.append(data)
                start, end = pending_line()
                if start < 0:
                    raise Failure(f"QEMU exited before line {marker!r}")
                break
            if not select.select([self.process.stdout], [], [], min(remaining, 1))[0]:
                continue
            data = os.read(self.process.stdout.fileno(), 65536)
            if not data:
                continue
            self.append(data)
            start, end = pending_line()
        self.pending = self.pending[end:]

    def append(self, data):
        self.log.write(data)
        self.full.extend(data)
        self.pending.extend(data)

    def send(self, command):
        while select.select([self.process.stdout], [], [], 0)[0]:
            data = os.read(self.process.stdout.fileno(), 65536)
            if not data:
                break
            self.append(data)
        self.process.stdin.write(command.encode() + b"\n")
        self.process.stdin.flush()
        return len(self.full)


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def require_file(path, option):
    if not path.is_file():
        raise Failure(f"{option} is not a file: {path}")
    return path


def require_sha256(path, expected, option):
    actual = sha256_file(path)
    if actual != expected:
        raise Failure(f"{option} SHA-256 mismatch: expected {expected}, got {actual}")
    return actual


def verify_sha256_manifest(directory, manifest, option):
    result = subprocess.run(
        ["sha256sum", "--check", str(manifest)], cwd=directory,
        capture_output=True, text=True,
    )
    if result.returncode:
        details = (result.stdout + result.stderr).strip()
        raise Failure(f"{option} input hash check failed: {details}")


def validate_genfw(path):
    data = require_file(path, "EDK2 GenFw").read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise Failure("EDK2 GenFw is not an ELF executable")
    if data[4] != 2 or data[5] != 1 or data[6] != 1:
        raise Failure("EDK2 GenFw must be a 64-bit little-endian ELF")
    elf_type, machine = struct.unpack_from("<HH", data, 16)
    entry = struct.unpack_from("<Q", data, 24)[0]
    if elf_type not in (2, 3) or machine not in (62, 183) or entry == 0:
        raise Failure(
            f"EDK2 GenFw ELF structure invalid: type={elf_type}, "
            f"machine={machine}, entry=0x{entry:x}")
    result = subprocess.run(
        [str(path), "--version"], capture_output=True, text=True,
    )
    version = (result.stdout + result.stderr).strip()
    if result.returncode or "GenFw Version" not in version:
        raise Failure(f"EDK2 GenFw did not run successfully: {version!r}")
    return {"machine": machine, "entry": entry,
            "version": version.splitlines()[0]}


def validate_efi_application(path):
    data = require_file(path, "--chain").read_bytes()
    if len(data) < 64 or data[:2] != b"MZ":
        raise Failure("--chain is missing the DOS/PE signature")
    pe_offset = struct.unpack_from("<I", data, 0x3c)[0]
    if pe_offset + 24 > len(data) or data[pe_offset:pe_offset + 4] != b"PE\0\0":
        raise Failure("--chain has an invalid PE/COFF header")
    machine, sections = struct.unpack_from("<HH", data, pe_offset + 4)
    optional_size = struct.unpack_from("<H", data, pe_offset + 20)[0]
    optional = pe_offset + 24
    if sections == 0 or optional_size < 112 or optional + optional_size > len(data):
        raise Failure("--chain has an incomplete PE32+ optional header")
    magic = struct.unpack_from("<H", data, optional)[0]
    entry = struct.unpack_from("<I", data, optional + 16)[0]
    image_size = struct.unpack_from("<I", data, optional + 56)[0]
    subsystem = struct.unpack_from("<H", data, optional + 68)[0]
    if magic != 0x20b:
        raise Failure(f"--chain is not PE32+: optional-header magic=0x{magic:x}")
    if machine != 0xaa64:
        raise Failure(f"--chain machine is 0x{machine:04x}, expected ARM64")
    if subsystem != 10:
        raise Failure(
            f"--chain subsystem is {subsystem}, expected EFI application")
    if entry == 0 or image_size == 0 or entry >= image_size:
        raise Failure("--chain has an invalid PE entry point")
    section_offset = optional + optional_size
    entry_section = None
    for index in range(sections):
        offset = section_offset + index * 40
        if offset + 40 > len(data):
            raise Failure("--chain has a truncated PE section table")
        name = data[offset:offset + 8].split(b"\0", 1)[0].decode(
            errors="replace")
        virtual_size, virtual_address, raw_size = struct.unpack_from(
            "<III", data, offset + 8)
        characteristics = struct.unpack_from("<I", data, offset + 36)[0]
        span = max(virtual_size, raw_size)
        if virtual_address <= entry < virtual_address + span:
            if not characteristics & 0x20000000:
                raise Failure("--chain entry point is not in executable code")
            entry_section = name
            break
    if entry_section is None:
        raise Failure("--chain entry point is outside PE sections")
    return {"machine": machine, "subsystem": subsystem,
            "entry": entry, "image_size": image_size,
            "entry_section": entry_section}


def git_head(path, option):
    try:
        return subprocess.check_output(
            ["git", "-C", str(path), "rev-parse", "HEAD"], text=True,
        ).strip().lower()
    except subprocess.SubprocessError as error:
        raise Failure(f"{option} is not a git checkout: {path}") from error


def prepare_grub(args):
    environment = dict(
        os.environ, GRUB_SOURCE=str(args.grub_source),
        GRUB_GNULIB=str(args.grub_gnulib),
    )
    subprocess.run(
        ["bash", str(TOP / "utils/prepare-efi-grub-fixture.sh")],
        check=True, env=environment,
    )


def grub_source(args, output, grub_image):
    source = args.grub_source.resolve()
    if not (source / ".git").exists():
        raise Failure(f"--grub-source is not a git checkout: {source}")
    commit = subprocess.check_output(
        ["git", "-C", str(source), "rev-parse", "HEAD"], text=True
    ).strip().lower()
    if commit != GRUB_SOURCE_COMMIT:
        raise Failure(
            f"GRUB source mismatch: expected {GRUB_SOURCE_COMMIT}, got {commit}")
    tag = subprocess.check_output(
        ["git", "-C", str(source), "describe", "--tags", "--exact-match"],
        text=True,
    ).strip()
    if tag != GRUB_SOURCE_TAG:
        raise Failure(f"GRUB source is not tagged {GRUB_SOURCE_TAG}")
    dirty = subprocess.check_output(
        ["git", "-C", str(source), "status", "--porcelain"], text=True,
    ).strip()
    if dirty:
        raise Failure(f"GRUB command or loader sources are modified: {dirty}")
    build = args.build / "grub-build"
    install = args.build / "grub-install"
    environment = dict(os.environ, O=str(args.build), GRUB_SOURCE=str(source),
                       GRUB_GNULIB=str(args.grub_gnulib),
                       GRUB_BUILD=str(build), GRUB_INSTALL=str(install))
    subprocess.run(
        ["bash", str(TOP / "utils/build-efi-grub.sh")],
        check=True, env=environment,
    )
    executable = install / "usr/bin/grub-mkstandalone"
    editenv = install / "usr/bin/grub-editenv"
    module_dir = install / "usr/lib/grub/arm64-efi"
    if (not executable.is_file() or not editenv.is_file() or
            not module_dir.is_dir()):
        raise Failure("built GRUB tools or ARM64 modules are missing")
    version = subprocess.check_output(
        [str(executable), "--version"], text=True).strip()
    builder_sha = sha256_file(executable)
    config = output / "grub.cfg"
    config.write_text(MENU_CONFIG)
    modules = "all_video boot chain configfile efi_gop echo fat gzio linux "
    modules += "loadenv ls lsefi normal part_gpt part_msdos search "
    modules += "search_fs_file serial videoinfo"
    command = [
        str(executable), f"--directory={module_dir}",
        "--format=arm64-efi", f"--modules={modules}",
        "--locales=", "--fonts=", "--themes=", "--output", str(grub_image),
        f"boot/grub/grub.cfg={config}",
    ]
    subprocess.run(command, check=True, stdout=subprocess.PIPE,
                   stderr=subprocess.STDOUT, text=True)
    image_sha = sha256_file(grub_image)
    provenance = (
        f"source=GNU GRUB upstream\ntag={tag}\ncommit={commit}\n"
        f"version={version}\nbuilder={executable}\n"
        f"builder_sha256={builder_sha}\ngrubaa64_sha256={image_sha}\n"
        f"gnulib_commit={GNULIB_COMMIT}\n"
        f"linux_source_commit={LINUX_SOURCE_COMMIT}\n"
        f"linux_image_sha256={args.linux_image_sha256}\n"
        f"linux_initramfs_sha256={args.linux_initrd_sha256}\n"
        f"edk2_commit={EDK2_COMMIT}\n"
        f"edk2_required_submodules={len(args.edk2_submodules)}\n"
        f"edk2_genfw_host={platform.machine()}\n"
        f"edk2_genfw_version={args.genfw_metadata['version']}\n"
        f"edk2_genfw_elf_machine=0x{args.genfw_metadata['machine']:04x}\n"
        f"edk2_hello_world_pe_machine=0x{args.hello_world_metadata['machine']:04x}\n"
        f"edk2_hello_world_subsystem={args.hello_world_metadata['subsystem']}\n"
        f"edk2_hello_world_entry_rva=0x{args.hello_world_metadata['entry']:x}\n"
        f"edk2_hello_world_entry_section={args.hello_world_metadata['entry_section']}\n"
        f"hello_world_dsc_sha256={sha256_file(TOP / 'utils/efi-fixtures/hello-world.dsc')}\n"
        f"hello_world_inputs_manifest_sha256={sha256_file(HELLOWORLD_INPUTS)}\n"
        f"edk2_inputs_manifest_sha256={sha256_file(EDK2_INPUTS)}\n"
        f"busybox_sha256={BUSYBOX_SHA256}\n"
    )
    (output / "grub-provenance.txt").write_text(provenance)
    print(
        f"GRUB provenance: {tag} {commit}, {version}, "
        f"grubaa64.efi sha256={image_sha}",
        flush=True,
    )
    return image_sha


def verify_edk2_inputs(edk2):
    if git_head(edk2, "EDK2 source") != EDK2_COMMIT:
        raise Failure(f"EDK2 source is not pinned to {EDK2_COMMIT}")
    verify_sha256_manifest(TOP, HELLOWORLD_INPUTS, "HelloWorld fixture")
    verify_sha256_manifest(edk2, EDK2_INPUTS, "EDK2 HelloWorld")
    source_paths = [
        "BaseTools/Conf", "BaseTools/Source/Python",
        "BaseTools/Source/C/GenFw", "MdeModulePkg/Application/HelloWorld",
        "MdeModulePkg/Include", "MdePkg/Include",
        "MdePkg/Library/BaseLib", "MdePkg/Library/BaseMemoryLib",
        "MdePkg/Library/BaseDebugLibNull", "MdePkg/Library/BasePcdLibNull",
        "MdePkg/Library/BasePrintLib", "MdePkg/Library/UefiMemoryAllocationLib",
        "MdePkg/Library/UefiDevicePathLib", "MdePkg/Library/UefiLib",
        "MdePkg/Library/UefiBootServicesTableLib",
        "MdePkg/Library/UefiRuntimeServicesTableLib",
        "MdePkg/Library/UefiApplicationEntryPoint",
        "MdePkg/Library/StackCheckLibNull",
        "MdePkg/Library/CompilerIntrinsicsLib",
    ]
    dirty = subprocess.check_output(
        ["git", "-C", str(edk2), "status", "--porcelain",
         "--untracked-files=normal", "--", *source_paths], text=True,
    ).strip()
    if dirty:
        raise Failure(f"EDK2 HelloWorld source inputs are modified: {dirty}")
    tree = subprocess.check_output(
        ["git", "-C", str(edk2), "ls-tree", "-r", "HEAD", "--", *source_paths],
        text=True,
    )
    submodules = [line.split("\t", 1)[1] for line in tree.splitlines()
                  if line.startswith("160000 ")]
    for path in submodules:
        status = subprocess.check_output(
            ["git", "-C", str(edk2), "submodule", "status", "--", path],
            text=True,
        ).strip()
        if not status or status[0] != " ":
            raise Failure(f"EDK2 input submodule is not at its pin: {path}")
    return submodules


def build_linux(args):
    source = Path(os.environ.get("LINUX_SOURCE", "/mnt/linux-mainline"))
    if git_head(source, "Linux source") != LINUX_SOURCE_COMMIT:
        raise Failure(f"Linux source is not pinned to {LINUX_SOURCE_COMMIT}")
    require_sha256(args.busybox, BUSYBOX_SHA256, "--busybox")
    if not args.linux.is_file() or not args.linux_initrd.is_file():
        environment = dict(os.environ, O=str(args.build),
                           GRUB_BUSYBOX=str(args.busybox))
        subprocess.run(
            ["bash", str(TOP / "utils/build-efi-grub-linux.sh")],
            check=True, env=environment,
        )
    require_file(args.linux, "--linux")
    require_file(args.linux_initrd, "--linux-initrd")
    args.linux_image_sha256 = sha256_file(args.linux)
    args.linux_initrd_sha256 = sha256_file(args.linux_initrd)


def build_chainloader(args):
    edk2 = Path(os.environ.get("EDK2_DIR", "/home/bigfoot/code/edk2"))
    args.edk2_submodules = verify_edk2_inputs(edk2)
    basetools_bin = subprocess.check_output(
        ["bash", str(TOP / "utils/build-edk2-basetools.sh"),
         str(args.build), str(edk2)],
        cwd=TOP, text=True,
    ).strip()
    genfw = Path(basetools_bin) / "GenFw"
    args.genfw_metadata = validate_genfw(genfw)
    expected_chain = (args.build /
                     "edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi")
    if args.chain.resolve() == expected_chain.resolve():
        subprocess.run(
            ["bash", str(TOP / "utils/build-efi-hello-world.sh")],
            cwd=TOP, env=dict(os.environ, O=str(args.build), EDK2_DIR=str(edk2)),
            check=True,
        )
    args.hello_world_metadata = validate_efi_application(args.chain)


def stage(args, cpus):
    directory = args.output / f"grub-smp{cpus}"
    shutil.rmtree(directory, ignore_errors=True)
    esp = directory / "esp"
    boot = esp / "EFI/BOOT"
    boot.mkdir(parents=True)
    shutil.copyfile(args.grub, boot / "BOOTAA64.EFI")
    shutil.copyfile(args.linux, boot / "Image")
    shutil.copyfile(args.linux_initrd, boot / "initramfs.cpio")
    shutil.copyfile(args.chain, boot / "CHAIN.EFI")
    (boot / "grubenv").touch()
    subprocess.run([str(args.grub_editenv), str(boot / "grubenv"), "create"],
                   check=True)
    root = directory / "aux-root"
    root.mkdir()
    with args.initramfs.open("rb") as archive:
        subprocess.run(
            ["cpio", "-idmu", "--quiet", "--no-absolute-filenames"],
            cwd=root, stdin=archive, check=True,
        )
    efi_dir = root / "efi"
    efi_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(args.grub, efi_dir / "BOOTAA64.EFI")
    members = sorted(
        path.relative_to(root).as_posix().encode() + b"\0"
        for path in root.rglob("*")
    )
    with (directory / "aux-initramfs.cpio").open("wb") as output:
        subprocess.run(
            ["cpio", "--null", "--create", "--format=newc", "--quiet"],
            cwd=root, input=b"".join(members), stdout=output, check=True,
        )
    return directory, esp


def qemu_accelerator(args):
    accelerator = os.environ.get("QEMU_ACCEL")
    if not accelerator:
        accelerator = subprocess.check_output(
            ["bash", str(TOP / "utils/qemu-accel.sh"), args.qemu], text=True
        ).strip()
    return accelerator


def qemu_args(args, directory, esp, cpus):
    accelerator = args.accelerator
    if args.require_kvm and accelerator != "kvm":
        raise Failure(f"KVM required, QEMU selected {accelerator}")
    cpu = default_guest_cpu(accelerator, REQUESTED_CPU)
    return [
        args.qemu,
        "-machine", "virt,virtualization=off,acpi=on,gic-version=2",
        "-accel", accelerator,
        "-cpu", cpu,
        "-smp", str(cpus),
        "-m", "1024M",
        "-display", "none",
        "-monitor", "none",
        "-nic", "none",
        "-no-reboot",
        "-device", "virtio-rng-pci",
        "-device", "virtio-gpu-pci,xres=320,yres=240",
        "-kernel", str(args.kernel),
        "-initrd", str(directory / "aux-initramfs.cpio"),
        "-append", "loglevel=6 rdinit=/bin/sh usb_gadget_functions=adb",
        "-drive", f"file=fat:rw:{esp},format=raw,media=disk",
        "-serial", "stdio",
    ]


def stop(process):
    if process.poll() is not None:
        return
    process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=10)


def run_guest(args, cpus):
    directory, esp = stage(args, cpus)
    command = qemu_args(args, directory, esp, cpus)
    (directory / "qemu-argv.txt").write_text("\n".join(command) + "\n")
    log_path = directory / "serial.log"
    with log_path.open("wb", buffering=0) as log:
        process = subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, bufsize=0,
        )
        console = Console(process, log)
        try:
            console.receive("init: starting /bin/sh")
            console.send("efi run /efi/BOOTAA64.EFI -exit")
            console.receive("GRUB_COMPAT_MENU_SELECTED")
            console.receive("GRUB_COMPAT_BLOCKIO_SFS_OK")
            console.receive("GRUB_COMPAT_ENV_ROUNDTRIP_OK")
            console.receive("GRUB_COMPAT_CHAINLOADER")
            console.receive("UEFI Hello World!")
            console.receive("GRUB_COMPAT_CHAIN_RETURNED")
            console.receive("GRUB_COMPAT_LINUX_INITRD_STAGED")
            console.receive("Loaded initrd from LINUX_EFI_INITRD_MEDIA_GUID device path")
            console.receive("EFI Linux shell ready", 180)
            output_offset = console.send(LINUX_INITRD_COMMAND)
            console.receive_line(LINUX_INITRD_MARKER, after=output_offset)
            console.receive_line(LINUX_INITRD_STATUS, after=output_offset)
        finally:
            stop(process)
            process.stdin.close()
            process.stdout.close()
    text = log_path.read_bytes()
    if b"GRUB-COMPAT-MENU" not in text:
        raise Failure(f"GRUB menu was not displayed: {log_path}")
    for marker in (b"block", b"simple FS", b"GOP", b"EFI GOP driver"):
        if marker not in text:
            raise Failure(f"GRUB did not enumerate EFI protocol {marker!r}: {log_path}")
    pci_io = any(line.strip() == b"PCI" for line in text.splitlines())
    print(f"EFI PciIo enumeration: {'present' if pci_io else 'absent'} ({log_path})",
          flush=True)
    environment = subprocess.check_output(
        [str(args.grub_editenv),
         str(directory / "esp/EFI/BOOT/grubenv"), "list"],
        text=True,
    )
    if "grub_compat_value=roundtrip" not in environment:
        raise Failure(f"GRUB environment was not persisted: {environment!r}")
    return log_path


def parse_args():
    build = Path(os.environ.get("O", TOP / "build-agent2")).resolve()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=build)
    parser.add_argument("--kernel", type=Path)
    parser.add_argument("--initramfs", type=Path)
    parser.add_argument("--linux", type=Path)
    parser.add_argument("--linux-initrd", type=Path)
    parser.add_argument("--busybox", type=Path,
                        default=Path(os.environ.get("GRUB_BUSYBOX", "/usr/bin/busybox")))
    parser.add_argument("--chain", type=Path)
    parser.add_argument("--grub-source", type=Path)
    parser.add_argument("--grub-gnulib", type=Path)
    parser.add_argument("--qemu", default=os.environ.get(
        "QEMU", "qemu-system-aarch64"))
    parser.add_argument("--output", type=Path)
    parser.add_argument("--require-kvm", action="store_true")
    return parser.parse_args()


def main():
    args = parse_args()
    args.build = args.build.resolve()
    if args.kernel is None:
        args.kernel = args.build / "kernel.kern"
    if args.initramfs is None:
        args.initramfs = args.build / "test-initramfs.cpio"
    if args.linux is None:
        args.linux = args.build / "linux-efi-build/arch/arm64/boot/Image"
    if args.linux_initrd is None:
        args.linux_initrd = args.build / "linux-efi-initramfs.cpio"
    if args.chain is None:
        args.chain = args.build / "edk2-hello/RELEASE_GCC5/AARCH64/HelloWorld.efi"
    if args.grub_source is None:
        args.grub_source = Path(os.environ.get(
            "GRUB_SOURCE", TOP / "utils/efi-fixtures/grub/upstream"))
    if args.grub_gnulib is None:
        args.grub_gnulib = Path(os.environ.get(
            "GRUB_GNULIB", TOP / "utils/efi-fixtures/grub/gnulib"))
    if args.output is None:
        args.output = args.build / "efi-grub"
    args.grub_source = args.grub_source.resolve()
    args.grub_gnulib = args.grub_gnulib.resolve()
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    grub_image = args.build / "grubaa64.efi"
    try:
        args.accelerator = qemu_accelerator(args)
        if args.require_kvm and args.accelerator != "kvm":
            raise Failure(f"KVM required, QEMU selected {args.accelerator}")
        for option, path in (
            ("--kernel", args.kernel), ("--initramfs", args.initramfs),
            ("--busybox", args.busybox),
        ):
            require_file(path, option)
        prepare_grub(args)
        build_chainloader(args)
        require_file(args.chain, "--chain")
        build_linux(args)
        grub_source(args, args.output, grub_image)
        args.grub = grub_image
        args.grub_editenv = args.build / "grub-install/usr/bin/grub-editenv"
        for cpus in (1, 4):
            log = run_guest(args, cpus)
            print(f"PASS: unmodified GRUB compatibility SMP{cpus} ({log})", flush=True)
    except (Failure, OSError, subprocess.SubprocessError) as error:
        for path in sorted(args.output.glob("grub-smp*/serial.log")):
            print(f"\n--- {path} (tail) ---", file=sys.stderr)
            for line in path.read_bytes().splitlines()[-100:]:
                print(line.decode(errors="replace"), file=sys.stderr)
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

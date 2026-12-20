#!/usr/bin/env python3
"""Exercise raw fscrypt fixture images in a Linux QEMU guest."""

import argparse
import importlib.util
import json
import os
import platform
import shutil
import subprocess
import tempfile
from pathlib import Path


TOPDIR = Path(__file__).resolve().parent.parent
MODULES_ROOT = Path("/usr/lib/modules")
GUEST_SOURCE = Path(__file__).with_name("userdata-qemu-guest.c")


def load_image_tool():
    spec = importlib.util.spec_from_file_location(
        "userdata_image", Path(__file__).with_name("userdata-image.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run(command, **kwargs):
    return subprocess.run(command, check=True, **kwargs)


def install_root_file(source, destination):
    run(["sudo", "-n", "install", "-m", "0644", str(source),
         str(destination)])


def kernel_release():
    release = platform.release()
    module_root = MODULES_ROOT / release
    if not module_root.is_dir():
        raise RuntimeError(f"no module tree for host release {release}")
    if not (module_root / "vmlinuz").is_file():
        raise RuntimeError(f"no matching kernel image for host release {release}")
    return release


def build_base_initramfs(release, path):
    run(["sudo", "-n", "mkinitcpio", "-k", release, "-g", str(path)])
    run(["sudo", "-n", "chown", f"{os.getuid()}:{os.getgid()}", str(path)])


def copy_kernel_modules(release, initramfs_root, modules):
    module_root = MODULES_ROOT / release
    copied_modules = []
    for module in modules:
        result = subprocess.run(
            ["modprobe", "--show-depends", "--set-version", release, module],
            check=False, capture_output=True, text=True)
        if result.returncode != 0:
            raise RuntimeError(
                f"cannot resolve kernel module {module}: "
                f"{result.stderr.strip()}")
        found = False
        copied_any = False
        for line in result.stdout.splitlines():
            fields = line.split()
            if len(fields) != 2:
                continue
            if fields[0] == "builtin":
                found = True
                continue
            if fields[0] != "insmod":
                continue
            found = True
            source = Path(fields[1]).resolve()
            try:
                relative = source.relative_to(module_root.resolve())
            except ValueError as error:
                raise RuntimeError(
                    f"module path is outside {module_root}") from error
            destination = initramfs_root / "usr/lib/modules" / release / relative
            run(["sudo", "-n", "install", "-D", "-m", "0644", str(source),
                 str(destination)])
            copied_any = True
        if not found:
            raise RuntimeError(f"modprobe did not identify kernel module {module}")
        if copied_any:
            copied_modules.append(module)
    run(["sudo", "-n", "depmod", "-b", str(initramfs_root), release])
    for module in copied_modules:
        result = subprocess.run(
            ["modprobe", "--show-depends", "--dirname", str(initramfs_root),
             "--set-version", release, module],
            check=False, capture_output=True, text=True)
        if result.returncode != 0:
            raise RuntimeError(
                f"kernel module {module} is missing from the guest initramfs: "
                f"{result.stderr.strip()}")
    return copied_modules


def build_guest_initramfs(filesystem, master_key, release, base_initramfs,
                          directory, helper, modules):
    root = directory / f"initramfs-root-{filesystem}"
    root.mkdir()
    run(["sudo", "-n", "lsinitcpio", "-x", str(base_initramfs)], cwd=root)
    run(["sudo", "-n", "chown", "-R", f"{os.getuid()}:{os.getgid()}",
         str(root)])
    run(["sudo", "-n", "install", "-D", "-m", "0755", str(helper),
         str(root / "userdata-init")])
    key_file = directory / f"userdata-key-{filesystem}.bin"
    key_file.write_bytes(master_key)
    run(["sudo", "-n", "install", "-D", "-m", "0400", str(key_file),
         str(root / "userdata-test.key")])
    fs_file = directory / f"userdata-fs-{filesystem}.txt"
    fs_file.write_bytes(filesystem.encode().ljust(15, b"\0"))
    run(["sudo", "-n", "install", "-D", "-m", "0400", str(fs_file),
         str(root / "userdata-test.fs")])
    loaded = copy_kernel_modules(release, root, modules)
    modules_file = directory / f"userdata-modules-{filesystem}.txt"
    modules_file.write_text("".join(f"{module}\n" for module in loaded))
    run(["sudo", "-n", "install", "-D", "-m", "0400", str(modules_file),
         str(root / "userdata-test.modules")])
    run(["sudo", "-n", "chown", "-R", f"{os.getuid()}:{os.getgid()}",
         str(root)])
    archive = directory / f"overlay-{filesystem}.cpio"
    members = subprocess.run(["sudo", "-n", "find", ".", "-print0"],
                             cwd=root, check=True, capture_output=True).stdout
    with open(archive, "wb") as output:
        run(["sudo", "-n", "cpio", "--null", "--quiet", "-o",
             "--format=newc", "--owner=0:0"], cwd=root, input=members,
            stdout=output)
    return archive


def host_config():
    machine = platform.machine()
    if machine == "x86_64":
        return {
            "qemu_env": "QEMU_X86_64",
            "qemu_default": "qemu-system-x86_64",
            "machine": "q35,accel=kvm",
            "console": "ttyS0,115200n8",
            "block_device": "virtio-blk-pci,drive=userdata",
            "modules": ("virtio_pci", "virtio_blk", "xts", "cts"),
        }
    if machine in ("aarch64", "arm64"):
        return {
            "qemu_env": "QEMU_AARCH64",
            "qemu_default": "qemu-system-aarch64",
            "machine": "virt,accel=kvm,gic-version=host",
            "console": "ttyAMA0,115200n8",
            "block_device": "virtio-blk-device,drive=userdata",
            "modules": ("virtio_mmio", "virtio_blk", "xts", "cts"),
        }
    raise RuntimeError(
        f"unsupported Linux reference guest host architecture: {machine}")


def test_initramfs(image_dir, run_dir, filesystem, manifest, image_tool,
                   kernel_source, release, base_initramfs, guest):
    image_path = image_dir / manifest["image"]
    master_key = bytes.fromhex(manifest["master_key_hex"])
    working_image = run_dir / f"guest-{filesystem}.img"
    shutil.copyfile(image_path, working_image)
    log = run_dir / f"guest-{filesystem}.log"
    stderr_log = run_dir / f"guest-{filesystem}.qemu-stderr.log"
    with tempfile.TemporaryDirectory(prefix=f"{filesystem}-", dir=run_dir) as temp:
        work = Path(temp)
        kernel = work / "vmlinuz-linux"
        install_root_file(kernel_source, kernel)
        helper = work / "userdata-init"
        run(["cc", "-static", "-O2", "-Wall", "-Wextra", "-Werror",
             str(GUEST_SOURCE), "-o", str(helper)])
        combined = build_guest_initramfs(filesystem, master_key, release,
                                         base_initramfs, work, helper,
                                         guest["modules"] + (filesystem,))
        cmdline = (f"console={guest['console']} loglevel=6 panic=-1 "
                   "rdinit=/userdata-init usb_gadget_functions=adb")
        if cmdline.count("usb_gadget_functions=") != 1:
            raise RuntimeError("guest command line must select ADB exactly once")
        qemu = os.environ.get(guest["qemu_env"], guest["qemu_default"])
        command = [qemu, "-machine", guest["machine"], "-cpu", "host",
                   "-smp", "1", "-m", "512", "-display", "none", "-monitor", "none",
                   "-no-reboot", "-kernel", str(kernel), "-initrd", str(combined),
                   "-append", cmdline, "-drive",
                   f"if=none,file={working_image},format=raw,id=userdata,cache=none",
                   "-device", guest["block_device"], "-serial", f"file:{log}"]
        try:
            with open(stderr_log, "w") as stderr:
                result = subprocess.run(command, check=False, timeout=180,
                                        stdout=subprocess.DEVNULL, stderr=stderr)
        except subprocess.TimeoutExpired as error:
            raise RuntimeError(f"{filesystem} QEMU guest timed out") from error
        if result.returncode != 0:
            raise RuntimeError(
                f"{filesystem} QEMU guest exited with {result.returncode}; "
                f"see {log} and {stderr_log}")
        output = log.read_text(errors="replace") if log.exists() else ""
        if "USERDATA-QEMU-PASS:" not in output:
            raise RuntimeError(f"{filesystem} guest did not report a completed test")
        verify_guest_image(working_image, filesystem, image_tool, master_key)
        working_image.unlink()
    print(f"QEMU Linux guest verified {filesystem} fscrypt read/write")


def verify_guest_image(image_path, filesystem, image_tool, master_key):
    stage = "loop attach"
    loop_device = subprocess.run(
        ["sudo", "-n", "losetup", "--find", "--show", str(image_path)],
        check=True, capture_output=True, text=True).stdout.strip()
    mountpoint = image_path.parent / f"host-verify-{filesystem}"
    mountpoint.mkdir(exist_ok=True)
    mounted = False
    try:
        stage = "host remount"
        image_tool.root(["mount", "-t", filesystem, "-o", "rw", loop_device,
                         str(mountpoint)])
        mounted = True
        stage = "host fscrypt key add"
        image_tool.add_fscrypt_key(mountpoint, master_key)
        stage = "host read guest write"
        expected = b"qemu guest write v1\n"
        actual = (mountpoint / "payload" / "guest-created.txt").read_bytes()
        if actual != expected:
            raise RuntimeError(f"host found an invalid {filesystem} guest write")
        data = (mountpoint / "payload" / "nested" / "secret.bin").read_bytes()
        expected_data = bytes((index * 73 + 19) & 0xFF for index in range(8192))
        if data != expected_data:
            raise RuntimeError(f"host found corrupted {filesystem} fixture data")
        stage = "host sync and unmount"
        image_tool.root(["sync", "-f", str(mountpoint)])
        image_tool.root(["umount", str(mountpoint)])
        mounted = False
        stage = "host filesystem check"
        image_tool.verify_plain_image(image_path, {
            "filesystem": filesystem,
            "image_sha256": image_tool.file_sha256(image_path),
        })
    except Exception as error:
        raise RuntimeError(f"host {filesystem} verification failed at {stage}: {error}") from error
    finally:
        if mounted:
            image_tool.root(["umount", str(mountpoint)])
        image_tool.root(["losetup", "-d", loop_device])
        mountpoint.rmdir()


def main(argv):
    parser = argparse.ArgumentParser()
    parser.add_argument("--images", type=Path, required=True)
    parser.add_argument("--run-dir", type=Path, required=True)
    parser.add_argument("--filesystems", default="ext4,f2fs")
    args = parser.parse_args(argv)
    guest = host_config()
    args.run_dir.mkdir(parents=True, exist_ok=True)
    image_tool = load_image_tool()
    release = kernel_release()
    kernel = MODULES_ROOT / release / "vmlinuz"
    with tempfile.TemporaryDirectory(prefix="base-initramfs-",
                                     dir=args.run_dir) as temp:
        base_initramfs = Path(temp) / f"initramfs-{release}.img"
        build_base_initramfs(release, base_initramfs)
        for filesystem in args.filesystems.split(","):
            if filesystem not in ("ext4", "f2fs"):
                raise ValueError(f"unsupported guest filesystem: {filesystem}")
            manifest_path = args.images / f"manifest-{filesystem}-fscrypt.json"
            manifest = json.loads(manifest_path.read_text())
            image_tool.verify_plain_image(args.images / manifest["image"], manifest)
            test_initramfs(args.images, args.run_dir, filesystem, manifest,
                           image_tool, kernel, release, base_initramfs, guest)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(os.sys.argv[1:]))
    except (OSError, RuntimeError, subprocess.CalledProcessError,
            ValueError) as error:
        print(f"userdata-qemu-test: {error}", file=os.sys.stderr)
        raise SystemExit(1)

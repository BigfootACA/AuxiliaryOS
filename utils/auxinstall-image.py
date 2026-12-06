#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Build a device-bound Android boot image on the signing host."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import secrets
import shutil
import subprocess
import tempfile
import time
from uuid import UUID

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

from auxinstall_image_cpio import personalize, ramdisk
from auxinstall_image_crypto import IMAGE_KINDS, binding, seal, stage2_key


validate_adb_keys = runpy.run_path(str(Path(__file__).with_name("validate-adb-keys.py")))["validate_data"]


def adb_key(path):
    data = path.read_bytes()
    if validate_adb_keys(data, path):
        raise ValueError("invalid browser adb key")
    lines = data.splitlines()
    if len(lines) != 1 or not lines[0]:
        raise ValueError("expected exactly one browser adb public key")
    return lines[0] + b"\n"


def keys(args):
    if args.test_vectors:
        if args.release_key or args.signing_seed:
            raise ValueError("test vectors and release credentials are mutually exclusive")
        doc = json.loads(args.test_vectors.read_bytes())
        if doc.get("test_only") is not True:
            raise ValueError("expected libauxinstall test-only vectors")
        fixture = doc["crypto"]
        return (bytes.fromhex(fixture["release_key"]),
                bytes.fromhex(fixture["test_keys"]["binding"]["seed"]))
    if not args.release_key or not args.signing_seed:
        raise ValueError("supply both --release-key and --signing-seed")
    return args.release_key.read_bytes(), args.signing_seed.read_bytes()


def pack_boot(args, kernel, initrd, boot):
    cmd = ["mkbootimg", "--header_version", str(args.header_version), "--ramdisk", initrd,
           "--cmdline", args.cmdline, "--output", boot]
    if args.header_version <= 1 and args.dtb:
        appended = boot.with_name("kernel-dtb")
        with appended.open("wb") as out:
            for path in (kernel, args.dtb):
                with path.open("rb") as stream:
                    shutil.copyfileobj(stream, out)
        kernel = appended
    elif args.header_version == 2:
        if not args.dtb:
            raise ValueError("header v2 needs --dtb")
        cmd.extend(["--dtb", args.dtb])
    elif args.dtb:
        raise ValueError("boot v3/v4 use the DTB from vendor_boot")
    if args.header_version <= 2:
        cmd.extend(["--pagesize", str(args.pagesize)])
    elif args.pagesize != 4096:
        raise ValueError("header v3/v4 requires a 4096-byte page")
    for name in ("base", "kernel_offset", "ramdisk_offset", "tags_offset", "dtb_offset"):
        if (value := getattr(args, name)) is not None:
            if args.header_version > 2 or (name == "dtb_offset" and args.header_version != 2):
                raise ValueError(f"{name} is not stored by this header version")
            cmd.extend(["--" + name, value])
    for name in ("os_version", "os_patch_level"):
        if (value := getattr(args, name)) is not None:
            cmd.extend(["--" + name, value])
    subprocess.run(cmd + ["--kernel", kernel], check=True)
    if args.header_version <= 1 and args.dtb:
        kernel.unlink()


def build(args, temp):
    config = (args.build / "include/config/auto.conf").read_text().splitlines()
    enforcing = "CONFIG_AUXINSTALL_ENFORCING=y" in config
    if enforcing != (args.kind == "ram-installer"):
        raise ValueError("compiled enforcing mode does not match image kind")
    expiry = args.expires
    if args.kind == "persistent":
        if expiry is not None:
            raise ValueError("persistent images have no session expiry")
        expiry = 2**64 - 1
    elif expiry is None or not time.time() < expiry < 2**64 - 1:
        raise ValueError("ram-installer needs a future session expiry")
    install_id = UUID(args.install_id)
    if str(install_id) != args.install_id:
        raise ValueError("expected a canonical lowercase install id")
    kernel = args.build / "kernel.kern.gz"
    if kernel.stat().st_size == 0:
        raise ValueError("empty kernel")
    release_key, seed = keys(args)
    key = stage2_key(release_key, install_id.bytes, args.serial)
    artifact = secrets.token_bytes(16)
    if args.drop_build_adb_keys and args.kind != "persistent":
        raise ValueError("--drop-build-adb-keys requires a persistent image")
    with args.report_key.open("rb") as stream:
        report_key = stream.read(33)
    plain = personalize(args.stage2.read_bytes(), adb_key(args.adb_key), report_key,
                        not args.drop_build_adb_keys, validate_adb_keys)
    sealed = seal(key, artifact, secrets.token_bytes(12), plain)
    record = binding(Ed25519PrivateKey.from_private_bytes(seed), args.serial, install_id.bytes,
                     args.release, expiry, args.kind, artifact, sealed)
    initrd = temp / "ramdisk"
    initrd.write_bytes(ramdisk(record, sealed))
    boot = temp / "boot.img"
    pack_boot(args, kernel, initrd, boot)
    initrd.unlink()
    images = {"boot": boot}
    for name in ("init_boot", "vendor_boot", "dtbo", "vbmeta"):
        if (path := getattr(args, name)) is not None:
            images[name] = path
    rows = []
    for name, path in images.items():
        with path.open("rb") as stream:
            size = os.fstat(stream.fileno()).st_size
            if size == 0:
                raise ValueError(f"empty {name} image")
            rows.append({"partition": name, "bytes": size,
                         "sha256": hashlib.file_digest(stream, "sha256").hexdigest()})
    (temp / "slot-check.json").write_text(json.dumps(
        {"release_id": args.release, "images": rows}, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True, help="trusted kernel build directory")
    parser.add_argument("--stage2", type=Path, required=True, help="uncompressed newc initramfs")
    parser.add_argument("--kind", choices=IMAGE_KINDS, required=True)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--release", required=True)
    parser.add_argument("--install-id", required=True)
    parser.add_argument("--expires", type=int, help="ram-installer session expiry in Unix seconds")
    parser.add_argument("--adb-key", type=Path, required=True)
    parser.add_argument("--drop-build-adb-keys", action="store_true",
                        help="persistent only: trust only the supplied browser public key")
    parser.add_argument("--report-key", type=Path, required=True,
                        help="file containing the backend's raw 32-byte per-install report key")
    parser.add_argument("--test-vectors", type=Path, help="use public test-only signer credentials")
    parser.add_argument("--release-key", type=Path, help="signer-only raw 32-byte release key")
    parser.add_argument("--signing-seed", type=Path, help="signer-only raw Ed25519 binding seed")
    parser.add_argument("--header-version", type=int, choices=range(5), required=True)
    parser.add_argument("--os-version")
    parser.add_argument("--os-patch-level")
    parser.add_argument("--dtb", type=Path)
    parser.add_argument("--pagesize", type=int, choices=(2048, 4096, 8192, 16384), default=4096)
    for name in ("base", "kernel-offset", "ramdisk-offset", "tags-offset", "dtb-offset"):
        parser.add_argument("--" + name)
    parser.add_argument("--cmdline", default="")
    for name in ("init-boot", "vendor-boot", "dtbo", "vbmeta"):
        parser.add_argument("--" + name, type=Path, help="companion image for slot readback")
    parser.add_argument("--output", type=Path, required=True, help="new output directory")
    args = parser.parse_args()
    try:
        if args.output.exists():
            raise ValueError("output directory already exists")
        with tempfile.TemporaryDirectory(dir=args.output.parent) as scratch:
            bundle = Path(scratch) / "bundle"
            bundle.mkdir()
            build(args, bundle)
            bundle.rename(args.output)
    except (ValueError, KeyError, OSError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"auxinstall-image: {exc}\n")


if __name__ == "__main__":
    main()

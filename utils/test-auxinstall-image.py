#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the signer against owner vectors and unpack the images with Android tools."""

import argparse
import base64
import hashlib
import json
from pathlib import Path
import struct
import secrets
import stat
import subprocess
import sys
import tempfile
import time
from uuid import UUID

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305

from auxinstall_image_crypto import binding, seal, stage2_key
from auxinstall_image_cpio import entries


def check_vectors(v):
    raw = bytes.fromhex
    install_id = UUID(v["install_id"]).bytes
    serial = raw(v["board_serial_utf8"]).decode()
    key = stage2_key(raw(v["release_key"]), install_id, serial)
    assert key == raw(v["hkdf"]["stage2"]["okm"])
    fixture = next(s for s in v["seals"] if s["kind"] == 1)
    sealed = raw(fixture["sealed"])
    artifact = raw(fixture["artifact_id"])
    assert seal(key, artifact, sealed[:12], raw(fixture["plain"])) == sealed
    signing = Ed25519PrivateKey.from_private_bytes(raw(v["test_keys"]["binding"]["seed"]))
    for kind, expiry, field in (("ram-installer", v["binding"]["expires"], "record"),
                                ("persistent", 2**64 - 1, "persistent_record")):
        record = binding(signing, serial, install_id, "test-release", expiry, kind, artifact, sealed)
        assert record == raw(v["binding"][field])
    print("PASS HKDF, stage2 seal and both signed records match owner bytes")
    return signing.public_key(), key


def check_boot(work, vectors, fixture, public, key):
    root = work / "root"
    (root / "etc/adb").mkdir(parents=True)
    def public_line(fill, comment):
        return base64.b64encode(b"\x40\0\0\0" + bytes([fill]) * 520) + b" " + comment

    hosts = public_line(1, b"admin") + b"\r\n" + public_line(2, b"developer")
    (root / "etc/adb/adb_keys").write_bytes(hosts)
    (root / "init").write_bytes(b"stage2-init-test")
    (root / "init").chmod(0o755)
    template = work / "stage2.cpio"
    with template.open("wb") as output:
        subprocess.run(["cpio", "-o", "--quiet", "-H", "newc"], cwd=root,
                       input=b".\netc\netc/adb\netc/adb/adb_keys\ninit\n", stdout=output, check=True)
    browser = public_line(3, b"browser") + b"\n"
    (work / "key.pub").write_bytes(browser)
    report = secrets.token_bytes(32)
    (work / "report-key").write_bytes(report)
    kernel = work / "kernel.kern.gz"
    kernel.write_bytes(b"test-stage1-kernel")
    conf = work / "include/config/auto.conf"
    conf.parent.mkdir(parents=True)
    (work / "dtb").write_bytes(b"test-dtb")
    serial = bytes.fromhex(fixture["board_serial_utf8"]).decode()
    cli = [sys.executable, str(Path(__file__).with_name("auxinstall-image.py").resolve()),
           "--build", work, "--stage2", template, "--test-vectors", vectors,
           "--install-id", fixture["install_id"], "--serial", serial, "--release", "test-release",
           "--adb-key", work / "key.pub", "--report-key", work / "report-key"]
    for kind, header in (("ram-installer", 0), ("ram-installer", 2), ("persistent", 4), ("persistent", 3)):
        conf.write_text("CONFIG_AUXINSTALL_ENFORCING=y\n" if kind == "ram-installer" else "")
        out = work / f"{kind}-{header}"
        command = cli + ["--kind", kind, "--header-version", str(header), "--output", out]
        if header <= 2:
            command += ["--dtb", work / "dtb", "--expires", str(int(time.time()) + 3600)]
        if header == 3:
            command.append("--drop-build-adb-keys")
        subprocess.run(command, check=True)
        parts = work / f"{kind}-{header}-parts"
        subprocess.run(["unpack_bootimg", "--boot_img", out / "boot.img", "--out", parts],
                       stdout=subprocess.DEVNULL, check=True)
        assert (parts / "kernel").read_bytes() == kernel.read_bytes() + (b"test-dtb" if header == 0 else b"")
        if header == 2:
            assert (parts / "dtb").read_bytes() == b"test-dtb"
        subprocess.run(["cpio", "-id", "--quiet"], input=(parts / "ramdisk").read_bytes(),
                       cwd=parts, check=True)
        record = (parts / "auxinstall/AUXBIND1").read_bytes()
        sealed = (parts / "auxinstall/stage2.sealed").read_bytes()
        public.verify(record[-64:], record[:-64])
        fields = {}
        cursor = 8
        while cursor < len(record) - 64:
            tag, length = struct.unpack_from(">HH", record, cursor)
            fields[tag] = record[cursor + 4:cursor + 4 + length]
            cursor += 4 + length
        assert fields[7] == hashlib.sha256(sealed).digest()
        assert fields[8] == (b"\1" if kind == "ram-installer" else b"\2")
        plain = ChaCha20Poly1305(key).decrypt(sealed[:12], sealed[12:], b"AUXSEAL1\1" + fields[9])
        reports = [(fields, data) for name, fields, _, data, _ in entries(plain)
                   if name == b"etc/auxinstall/report.key"]
        assert len(reports) == 1
        meta, offset = reports[0]
        assert meta[1:5] == [stat.S_IFREG | 0o400, 0, 0, 1] and meta[6] == 32
        assert plain[offset:offset + 32] == report
        subprocess.run(["cpio", "-id", "--quiet"], cwd=parts, input=plain, check=True)
        expected_keys = browser if header == 3 else hosts + b"\n" + browser
        assert (parts / "etc/adb/adb_keys").read_bytes() == expected_keys
        assert (parts / "init").read_bytes() == b"stage2-init-test"
        assert (parts / "init").stat().st_mode & 0o777 == 0o755
        boot = (out / "boot.img").read_bytes()
        assert report not in boot and report not in (out / "slot-check.json").read_bytes()
        rows = json.loads((out / "slot-check.json").read_text())["images"]
        assert rows == [{"partition": "boot", "bytes": len(boot), "sha256": hashlib.sha256(boot).hexdigest()}]
        print(f"PASS {kind} boot v{header}, signature, seal, personalized rootfs and slot hash")
    conf.write_text("")
    bad =cli + ["--kind", "ram-installer", "--header-version", "4", "--output", work / "bad",
                 "--expires", str(int(time.time()) + 3600)]
    rejected = subprocess.run(bad, stderr=subprocess.PIPE)
    assert rejected.returncode and b"enforcing" in rejected.stderr and not (work / "bad").exists()
    print("PASS mismatched kernel rejected before output")
    conf.write_text("CONFIG_AUXINSTALL_ENFORCING=y\n")
    rejected = subprocess.run(bad + ["--drop-build-adb-keys"], stderr=subprocess.PIPE)
    assert rejected.returncode and b"persistent" in rejected.stderr and not (work / "bad").exists()
    for length in (31, 33):
        (work / "report-key").write_bytes(bytes(length))
        rejected = subprocess.run(bad, stderr=subprocess.PIPE)
        assert rejected.returncode and b"32 raw bytes" in rejected.stderr and not (work / "bad").exists()
    print("PASS RAM key removal and wrong report key lengths rejected")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("vectors", type=Path)
    args = parser.parse_args()
    document = json.loads(args.vectors.read_bytes())
    assert document["test_only"] is True
    fixture = document["crypto"]
    public, key = check_vectors(fixture)
    with tempfile.TemporaryDirectory() as tmp:
        check_boot(Path(tmp), args.vectors.resolve(), fixture, public, key)

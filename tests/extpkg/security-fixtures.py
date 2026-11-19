#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Regenerate security fixtures; temporary private keys never enter the tree."""
import hashlib
import json
import pathlib
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import zipfile


def sign_fixture(fixtures, archive, signer, entries):
    with tempfile.TemporaryDirectory(prefix="security-", dir=fixtures.parent) as scratch:
        key = pathlib.Path(scratch) / "key.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt",
                        "ec_paramgen_curve:P-256", "-out", str(key)], check=True)
        public = subprocess.check_output(["openssl", "pkey", "-in", str(key), "-pubout"])
        (fixtures / (signer + ".pem")).write_bytes(public)
        transcript = bytearray(b"AUXPKG1\n")
        with zipfile.ZipFile(fixtures / archive, "w") as target:
            for entry, data in entries:
                name = entry.filename.encode("ascii")
                target.writestr(entry, data)
                transcript += struct.pack("<IIQ", len(name), entry.external_attr, len(data))
                transcript += name + hashlib.sha256(data).digest()
            signature = subprocess.run(["openssl", "dgst", "-sha256", "-sign", str(key)],
                                       input=transcript, capture_output=True, check=True).stdout
            target.comment = ("AUXPKG1\n%s\n%s\n" % (signer, signature.hex())).encode("ascii")


def sign_with_sign_package(path, key, key_id, work):
    signed = work / (path.stem + "-signed" + path.suffix)
    if signed.exists():
        signed.unlink()
    shutil.copyfile(path, signed)
    subprocess.run(
        [sys.executable, "utils/sign-package.py", str(signed), str(key),
         key_id],
        check=True,
    )
    path.write_bytes(signed.read_bytes())


def tamper_zip(path, target, byte_index):
    with zipfile.ZipFile(path) as source:
        entries = [(entry, source.read(entry)) for entry in source.infolist()]
        comment = source.comment
    with zipfile.ZipFile(path, "w") as target_zip:
        for entry, data in entries:
            if entry.filename == target:
                data = bytearray(data)
                data[byte_index] ^= 1
                data = bytes(data)
            target_zip.writestr(entry, data)
        target_zip.comment = comment


def car_fixture(fixtures, entries):
    data = []
    for entry, content in entries:
        if entry.filename == "manifest.json":
            manifest = json.loads(content)
            manifest["id"] = "car-test"
            activity = manifest["activities"][0]
            activity["id"] = "car-test.main"
            manifest["shellPolicy"] = {"car": {"supported": True, "activities": [activity["id"]]}}
            manifest["activities"].append({"id": "car-test.video", "exported": True,
                                           "entry": {"view": "/apps/video.xml"}})
            content = json.dumps(manifest).encode()
        elif entry.filename == "apps/main.xml":
            video = zipfile.ZipInfo("apps/video.xml", entry.date_time)
            video.create_system, video.external_attr = entry.create_system, entry.external_attr
            data.append((video, content.replace(b"hello-world.main", b"car-test.video")))
            content = content.replace(b"hello-world.main", b"car-test.main")
        elif entry.filename == "hello-world.desktop":
            content = content.replace(b"launch hello-world hello-world.main", b"launch car-test car-test.main")
        data.append((entry, content))
    sign_fixture(fixtures, "car-test.zip", "car-test", data)


def main():
    fixtures = pathlib.Path(__file__).parent / "fixtures"
    with zipfile.ZipFile(fixtures / "hello-world-v2.zip") as source:
        entries = [(entry, source.read(entry)) for entry in source.infolist()]
    car_fixture(fixtures, entries)
    with tempfile.TemporaryDirectory(prefix="security-", dir=fixtures.parent) as scratch:
        scratch = pathlib.Path(scratch)
        signer = scratch / "signer.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt",
                        "ec_paramgen_curve:P-256", "-out", str(signer)], check=True)
        (fixtures / "signer.pem").write_bytes(
            subprocess.check_output(["openssl", "pkey", "-in", str(signer), "-pubout"])
        )
        clean = scratch / "hello-world-clean.zip"
        shutil.copyfile(fixtures / "hello-world.zip", clean)
        sign_with_sign_package(clean, signer, "selftest", scratch)
        shutil.copyfile(clean, fixtures / "hello-world.zip")
        shutil.copyfile(clean, fixtures / "tampered-manifest.zip")
        tamper_zip(fixtures / "tampered-manifest.zip", "manifest.json", 0)
        shutil.copyfile(clean, fixtures / "tampered-content.zip")
        tamper_zip(fixtures / "tampered-content.zip", "apps/main.xml", 0)
        for name in ("hello-world.zip", "hello-world-v2.zip",
                     "hello-world-fallback.zip", "sophon-theme.zip", "2048.zip"):
            sign_with_sign_package(fixtures / name, signer, "selftest", scratch)
        key = scratch / "other.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt",
                        "ec_paramgen_curve:P-256", "-out", str(key)], check=True)
        (fixtures / "other.pem").write_bytes(
            subprocess.check_output(["openssl", "pkey", "-in", str(key), "-pubout"])
        )
        wrong = scratch / "wrong-key-clean.zip"
        shutil.copyfile(fixtures / "hello-world.zip", wrong)
        sign_with_sign_package(wrong, key, "selftest", scratch)
        shutil.copyfile(wrong, fixtures / "wrong-key.zip")
        sign_with_sign_package(fixtures / "other-v2.zip", key, "other", scratch)
    with zipfile.ZipFile(fixtures / "unauthenticated-malformed.zip", "w") as target:
        for entry, data in entries:
            target.writestr(entry, b"{" if entry.filename == "manifest.json" else data)
    for encoding in ("utf8", "cp437"):
        path = fixtures / ("nonascii-" + encoding + ".zip")
        with zipfile.ZipFile(path, "w") as target:
            for entry, data in entries:
                target.writestr(entry, data)
            entry = zipfile.ZipInfo("caf\u00e9.txt" if encoding == "utf8" else "cafX.txt")
            entry.create_system = 3
            entry.external_attr = (stat.S_IFREG | 0o644) << 16
            target.writestr(entry, b"test")
        if encoding == "cp437":
            path.write_bytes(path.read_bytes().replace(b"cafX.txt", b"caf\x82.txt"))


if __name__ == "__main__":
    main()

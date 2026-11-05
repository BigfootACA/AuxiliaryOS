#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Regenerate security fixtures; temporary private keys never enter the tree."""
import hashlib
import pathlib
import stat
import struct
import subprocess
import tempfile
import zipfile


def main():
    fixtures = pathlib.Path(__file__).parent / "fixtures"
    with zipfile.ZipFile(fixtures / "hello-world-v2.zip") as source:
        entries = [(entry, source.read(entry)) for entry in source.infolist()]
    with tempfile.TemporaryDirectory(prefix="security-", dir=fixtures.parent) as scratch:
        key = pathlib.Path(scratch) / "key.pem"
        subprocess.run(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt",
                        "ec_paramgen_curve:P-256", "-out", str(key)], check=True)
        public = subprocess.check_output(["openssl", "pkey", "-in", str(key), "-pubout"])
        (fixtures / "other.pem").write_bytes(public)
        transcript = bytearray(b"AUXPKG1\n")
        with zipfile.ZipFile(fixtures / "other-v2.zip", "w") as target:
            for entry, data in entries:
                name = entry.filename.encode("ascii")
                target.writestr(entry, data)
                transcript += struct.pack("<IIQ", len(name), entry.external_attr, len(data))
                transcript += name + hashlib.sha256(data).digest()
            signature = subprocess.run(["openssl", "dgst", "-sha256", "-sign", str(key)],
                                       input=transcript, capture_output=True, check=True).stdout
            target.comment = b"AUXPKG1\nother\n" + signature.hex().encode("ascii") + b"\n"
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

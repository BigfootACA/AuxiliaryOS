#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Sign a ZIP package with an ECDSA P-256 key; print its public trust key.

Provision the public PEM as /keys/KEY_ID in the root-only confd namespace
security/pkgd. Never put a signing private key in an image or the repository.
"""
import argparse
import hashlib
import pathlib
import re
import struct
import subprocess
import zipfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=pathlib.Path)
    parser.add_argument("key", type=pathlib.Path)
    parser.add_argument("key_id")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]{0,63}", args.key_id):
        parser.error("invalid key identifier")
    public = subprocess.run(
        ["openssl", "pkey", "-in", str(args.key), "-text_pub", "-noout"],
        check=True, capture_output=True,
    ).stdout
    if b"ASN1 OID: prime256v1" not in public:
        parser.error("use an ECDSA P-256 key")
    transcript = bytearray(b"AUXPKG1\n")
    with zipfile.ZipFile(args.archive) as package:
        for entry in package.infolist():
            if entry.create_system != 3:
                parser.error("package entries must have Unix attributes")
            if not entry.filename.isascii():
                parser.error("package entry names must be ASCII")
            name = entry.filename.encode("ascii")
            data = package.read(entry)
            transcript += struct.pack("<IIQ", len(name), entry.external_attr, len(data))
            transcript += name + hashlib.sha256(data).digest()
    signature = subprocess.run(
        ["openssl", "dgst", "-sha256", "-sign", str(args.key)],
        input=transcript, check=True, capture_output=True,
    ).stdout
    if len(signature) > 80:
        parser.error("use an ECDSA P-256 key")
    with zipfile.ZipFile(args.archive, "a") as package:
        package.comment = b"AUXPKG1\n" + args.key_id.encode() + b"\n" + signature.hex().encode() + b"\n"
    subprocess.run(["openssl", "pkey", "-in", str(args.key), "-pubout"], check=True)


if __name__ == "__main__":
    main()

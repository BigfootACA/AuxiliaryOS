#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Create an AUXINSTALL1 signed installation-manifest envelope.

The manifest bytes are signed exactly as supplied. Keep the signing private
key on the host. Device trust keys are read-only image content.
"""
import argparse
import pathlib
import re
import subprocess

MAGIC = b"AUXINSTALL1\n"
MAX_MANIFEST = 64 * 1024
MAX_SIGNATURE = 80


def key_id(value):
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,63}", value):
        raise ValueError("invalid key identifier")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=pathlib.Path)
    parser.add_argument("key", type=pathlib.Path)
    parser.add_argument("key_id")
    parser.add_argument("version", type=int)
    parser.add_argument("output", type=pathlib.Path)
    args = parser.parse_args()
    try:
        key_id(args.key_id)
    except ValueError as error:
        parser.error(str(error))
    if not 0 < args.version < 1 << 64:
        parser.error("version must be a positive uint64")
    try:
        with args.manifest.open("rb") as source:
            manifest = source.read(MAX_MANIFEST + 1)
    except OSError as error:
        parser.error(str(error))
    if not manifest or len(manifest) > MAX_MANIFEST:
        parser.error("manifest is empty or too large")
    version = str(args.version).encode("ascii")
    length = str(len(manifest)).encode("ascii")
    header = MAGIC + args.key_id.encode("ascii") + b"\n" + version + b"\n" + length + b"\n"
    try:
        public = subprocess.run(
            ["openssl", "pkey", "-in", str(args.key), "-text_pub", "-noout"],
            check=True, capture_output=True,
        ).stdout
        if b"ASN1 OID: prime256v1" not in public:
            parser.error("use an ECDSA P-256 key")
        signature = subprocess.run(
            ["openssl", "dgst", "-sha256", "-sign", str(args.key)],
            input=header + manifest, check=True, capture_output=True,
        ).stdout
    except subprocess.CalledProcessError as error:
        parser.error(f"openssl {error.cmd[1]} failed (exit {error.returncode})")
    except OSError as error:
        parser.error(str(error))
    if not 8 <= len(signature) <= MAX_SIGNATURE:
        parser.error("ECDSA signature has an invalid length")
    try:
        args.output.write_bytes(header + str(len(signature)).encode("ascii") +
                               b"\n" + manifest + signature)
    except OSError as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()

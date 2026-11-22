#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Create an AUXINSTALL1 envelope for a JSON installation manifest."""

import argparse
import hashlib
import pathlib
import re

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey


MAGIC = b"AUXINSTALL1\n"
MAX_MANIFEST = 256 * 1024
SIGNATURE_SIZE = 64
KEY_ID_RE = re.compile(r"[0-9a-f]{16}\Z")


def load_private_key(path):
    data = path.read_bytes()
    if len(data) == 32:
        return Ed25519PrivateKey.from_private_bytes(data)
    key = serialization.load_pem_private_key(data, password=None)
    if not isinstance(key, Ed25519PrivateKey):
        raise ValueError("key is not an Ed25519 private key")
    return key


def key_id(public):
    return hashlib.sha256(public).digest()[:8].hex()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=pathlib.Path)
    parser.add_argument("key", type=pathlib.Path)
    parser.add_argument("key_id")
    parser.add_argument("version", type=int)
    parser.add_argument("output", type=pathlib.Path)
    args = parser.parse_args()
    if not KEY_ID_RE.fullmatch(args.key_id):
        parser.error("key ID must be 16 lowercase hexadecimal characters")
    if not 0 < args.version < 1 << 64:
        parser.error("version must be a positive uint64")
    try:
        private = load_private_key(args.key)
        public = private.public_key().public_bytes_raw()
        if key_id(public) != args.key_id:
            parser.error("key ID does not match the Ed25519 public key")
        manifest = args.manifest.read_bytes()
    except (OSError, ValueError) as error:
        parser.error(str(error))
    if not manifest or len(manifest) > MAX_MANIFEST:
        parser.error("manifest is empty or too large")
    header = (MAGIC + args.key_id.encode("ascii") + b"\n" +
              str(args.version).encode("ascii") + b"\n" +
              str(len(manifest)).encode("ascii") + b"\n64\n")
    signed = header + manifest
    signature = private.sign(signed)
    if len(signature) != SIGNATURE_SIZE:
        parser.error("Ed25519 signature has an invalid length")
    try:
        args.output.write_bytes(signed + signature)
    except OSError as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()

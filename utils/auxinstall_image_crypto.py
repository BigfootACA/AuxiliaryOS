# SPDX-License-Identifier: LGPL-3.0-or-later
"""Producer encodings for docs/auxinstall/{crypto,bind}.md."""

import hashlib
import re
import struct

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

IMAGE_KINDS = {"ram-installer": 1, "persistent": 2}


def stage2_key(release_key, install_id, serial):
    if len(release_key) != 32 or len(install_id) != 16:
        raise ValueError("invalid release key or install id length")
    serial = serial.encode("utf-8")
    if not 1 <= len(serial) <= 255 or b"\0" in serial:
        raise ValueError("invalid board serial")
    info = b"AUXOS-STAGE2-v1" + struct.pack(">H", len(serial)) + serial
    return HKDF(hashes.SHA512(), 32, install_id, info).derive(release_key)


def seal(key, artifact_id, nonce, plain):
    if len(artifact_id) != 16 or len(nonce) != 12:
        raise ValueError("invalid stage2 artifact id or nonce length")
    ad = b"AUXSEAL1\x01" + artifact_id
    return nonce + ChaCha20Poly1305(key).encrypt(nonce, plain, ad)


def binding(signing_key, serial, install_id, release, expires, kind, artifact_id, sealed):
    serial = serial.encode("utf-8")
    if not 1 <= len(serial) <= 255 or b"\0" in serial or len(install_id) != 16 or len(artifact_id) != 16:
        raise ValueError("invalid binding identifiers")
    if not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]{0,127}", release):
        raise ValueError("invalid release identifier")
    if not 0 < expires < 2**64 or (expires == 2**64 - 1) != (kind == "persistent"):
        raise ValueError("invalid expiry")
    public = signing_key.public_key().public_bytes(
        serialization.Encoding.Raw, serialization.PublicFormat.Raw)
    fields = (b"\0\x01", hashlib.sha256(public).digest()[:8], serial,
              install_id, release.encode("ascii"), expires.to_bytes(8, "big"),
              hashlib.sha256(sealed).digest(), bytes([IMAGE_KINDS[kind]]), artifact_id)
    message = b"AUXBIND1" + b"".join(
        struct.pack(">HH", tag, len(value)) + value for tag, value in enumerate(fields, 1))
    if len(message) + 64 > 576:
        raise ValueError("binding exceeds 576 bytes")
    return message + signing_key.sign(message)

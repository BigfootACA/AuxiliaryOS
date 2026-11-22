#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the Ed25519 AUXINSTALL1 signer and its manifest contract."""

import hashlib
import json
import pathlib
import subprocess
import tempfile

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey, Ed25519PublicKey

from importlib.machinery import SourceFileLoader


SIGNER_PATH = pathlib.Path(__file__).with_name("sign-install-manifest.py")
signer = SourceFileLoader("sign_install_manifest", str(SIGNER_PATH)).load_module()


def parse(envelope):
    if not envelope.startswith(signer.MAGIC):
        raise ValueError("bad magic")
    cursor = len(signer.MAGIC)
    fields = []
    for _ in range(4):
        end = envelope.find(b"\n", cursor)
        if end < 0:
            raise ValueError("truncated header")
        fields.append(envelope[cursor:end])
        cursor = end + 1
    key_id, version, body_size, signature_size = fields
    if len(key_id) != 16 or any(c not in b"0123456789abcdef" for c in key_id):
        raise ValueError("invalid key ID")
    if signature_size != b"64":
        raise ValueError("invalid signature size")
    body_size = int(body_size)
    if len(envelope) != cursor + body_size + 64:
        raise ValueError("truncated envelope")
    return key_id.decode(), int(version), envelope[cursor:cursor + body_size], envelope[cursor + body_size:]


def verify(envelope, public, floor=0):
    try:
        key_id, version, body, signature = parse(envelope)
        if version <= floor or key_id != signer.key_id(public):
            return False
        Ed25519PublicKey.from_public_bytes(public).verify(signature, envelope[:len(envelope) - 64])
        document = json.loads(body.decode("ascii"))
        fields = ["artifact_id", "role", "name", "kind", "plain_size", "cipher_size",
                  "cipher_sha256", "wrapped_cek", "target_partition", "image_sha256",
                  "partition_bytes", "partition_sha256", "plain_chunk_sha256"]
        return ([entry["role"] for entry in document["files"]] ==
                ["boot-image", "partition-image"] and
                all(list(entry) == fields for entry in document["files"]))
    except (InvalidSignature, ValueError, KeyError, IndexError, TypeError, UnicodeError,
            json.JSONDecodeError):
        return False


def main():
    private = Ed25519PrivateKey.from_private_bytes(bytes(range(32)))
    public = private.public_key().public_bytes_raw()
    kid = signer.key_id(public)
    digest = hashlib.sha256(b"abc").hexdigest()
    padded = hashlib.sha256(b"abc" + bytes(4093)).hexdigest()
    body = {
        "version": 1,
        "install_id": "00112233-4455-6677-8899-aabbccddeeff",
        "release_id": "test-release",
        "plan": {"windows_target_bytes": 0, "userdata_mode": "keep", "default_boot": "auxiliaryos"},
        "files": [
            {"artifact_id": "00112233445566778899aabbccddeeff", "role": "boot-image",
             "name": "boot.img", "kind": "plain", "plain_size": 3, "cipher_size": 3,
             "cipher_sha256": digest, "wrapped_cek": "", "target_partition": "boot",
             "image_sha256": digest, "partition_bytes": 4096, "partition_sha256": padded,
             "plain_chunk_sha256": []},
            {"artifact_id": "102132435465768798a9bacbdcedfeff",
             "role": "partition-image", "name": "system.img", "kind": "plain",
             "plain_size": 3, "cipher_size": 3, "cipher_sha256": digest, "wrapped_cek": "",
             "target_partition": "system", "image_sha256": digest, "partition_bytes": 8192,
             "partition_sha256": hashlib.sha256(b"xyz" + bytes(8189)).hexdigest(),
             "plain_chunk_sha256": []},
        ],
    }
    body["files"][1]["image_sha256"] = hashlib.sha256(b"xyz").hexdigest()
    body["files"][1]["cipher_sha256"] = body["files"][1]["image_sha256"]
    body["files"][1]["partition_sha256"] = hashlib.sha256(b"xyz" + bytes(8189)).hexdigest()
    manifest = json.dumps(body, separators=(",", ":")).encode("ascii")
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        key = root / "ed25519.key"
        source = root / "manifest.json"
        envelope_path = root / "manifest.signed"
        key.write_bytes(bytes(range(32)))
        source.write_bytes(manifest)
        subprocess.run(["python3", str(SIGNER_PATH), str(source), str(key), kid, "7",
                        str(envelope_path)], check=True)
        envelope = envelope_path.read_bytes()
        assert verify(envelope, public)
        assert not verify(envelope, public, floor=7)
        tampered = bytearray(envelope)
        tampered[len(signer.MAGIC) + 17] ^= 1
        assert not verify(bytes(tampered), public)
        tampered = bytearray(envelope)
        tampered[-1] ^= 1
        assert not verify(bytes(tampered), public)
        assert not verify(envelope[:-1], public)
        legacy = (b"AUXINSTALL1\ntest-key\n7\n2\n64\n{}" + bytes(64))
        assert not verify(legacy, public)
    print("PASS install signing rejects legacy envelope, tampering, downgrade, and truncation")


if __name__ == "__main__":
    main()

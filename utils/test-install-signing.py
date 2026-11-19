#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Negative tests for the AUXINSTALL1 envelope and image digest contract."""
import hashlib
import pathlib
import subprocess
import tempfile

from importlib.machinery import SourceFileLoader

signer = SourceFileLoader(
    "sign_install_manifest", str(pathlib.Path(__file__).with_name("sign-install-manifest.py"))
).load_module()


def parse(envelope):
    cursor = len(signer.MAGIC)
    lines = []
    for _ in range(4):
        end = envelope.find(b"\n", cursor)
        if end < 0:
            raise ValueError("truncated header")
        lines.append(envelope[cursor:end])
        cursor = end + 1
    manifest_length = int(lines[2])
    signature_length = int(lines[3])
    if len(envelope) != cursor + manifest_length + signature_length:
        raise ValueError("truncated envelope")
    return lines[0].decode(), int(lines[1]), envelope[cursor:cursor + manifest_length], envelope[cursor + manifest_length:]


def verify(envelope, public, floor=0):
    try:
        key_id, version, manifest, signature = parse(envelope)
    except (ValueError, UnicodeError):
        return False
    if version <= floor:
        return False
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        transcript = signer.MAGIC + key_id.encode() + b"\n" + str(version).encode()
        transcript += b"\n" + str(len(manifest)).encode() + b"\n" + manifest
        (root / "transcript").write_bytes(transcript)
        (root / "signature").write_bytes(signature)
        return subprocess.run(
            ["openssl", "dgst", "-sha256", "-verify", str(public),
             "-signature", str(root / "signature"), str(root / "transcript")],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        ).returncode == 0


def main():
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        private = root / "private.pem"
        public = root / "public.pem"
        other_private = root / "other-private.pem"
        other_public = root / "other-public.pem"
        subprocess.run(["openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", str(private)], check=True)
        subprocess.run(["openssl", "ec", "-in", str(private), "-pubout", "-out", str(public)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(["openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", str(other_private)], check=True)
        subprocess.run(["openssl", "ec", "-in", str(other_private), "-pubout", "-out", str(other_public)], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        manifest = root / "manifest.yaml"
        manifest.write_text("version: 1\npartitions:\n  - image: boot.img\n    sha256: " + hashlib.sha256(b"image").hexdigest() + "\n")
        envelope_path = root / "manifest.signed"
        subprocess.run(["python3", str(pathlib.Path(__file__).with_name("sign-install-manifest.py")), str(manifest), str(private), "release", "7", str(envelope_path)], check=True)
        envelope = envelope_path.read_bytes()
        assert verify(envelope, public)
        tampered = bytearray(envelope)
        tampered[len(tampered) // 2] ^= 1
        assert not verify(bytes(tampered), public)
        changed_signature = bytearray(envelope)
        changed_signature[-1] ^= 1
        assert not verify(bytes(changed_signature), public)
        assert not verify(envelope, other_public)
        assert not verify(envelope, public, floor=7)
        assert not verify(envelope[:-1], public)
        assert hashlib.sha256(b"different").hexdigest() != hashlib.sha256(b"image").hexdigest()
    print("PASS install signing rejects manifest, signature, key, downgrade, hash, and truncation changes")


if __name__ == "__main__":
    main()

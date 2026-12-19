#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Build a disposable signed write fixture from libauxinstall's test-only vectors."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import uuid

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.hkdf import HKDF


HERE = Path(__file__).resolve().parent
TOP = HERE.parents[2]
MIB = 1 << 20


def fixture_keys(crypto, serial):
    install_id = uuid.UUID(crypto["install_id"]).bytes
    release = bytes.fromhex(crypto["release_key"])
    info = struct.pack(">H", len(serial)) + serial
    return tuple(HKDF(hashes.SHA512(), 32, install_id, label + info).derive(release)
                 for label in (b"AUXOS-STAGE2-v1", b"AUXOS-CEK-WRAP-v1"))


def crc32c(data):
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 & -(crc & 1))
    return crc ^ 0xFFFFFFFF


def journal_record(kind, sequence, payload):
    header = b"AUXJ" + struct.pack("<HHIQ", 1, kind, len(payload), sequence)
    return header + struct.pack("<I", crc32c(header + payload)) + payload


def interrupted_journal(install_id, version, manifest, active, target):
    """A transaction bound to the disk `vda`, interrupted after it began on slot `active`."""
    binding = json.dumps(dict(install_id=install_id, version=version,
                              manifest_sha256=hashlib.sha256(manifest).hexdigest(),
                              active_slot=active, target_slot=target,
                              device_id="vda:254:0"), separators=(",", ":")).encode()
    state = json.dumps(dict(state="interrupted"), separators=(",", ":")).encode()
    return journal_record(1, 1, binding) + journal_record(5, 2, state)


def prepare(output, vectors, include, serial=None):
    source = json.loads(vectors.read_text())
    if source["test_only"] is not True or source["format"] != "AUXINSTALL1-v1":
        raise ValueError("expected libauxinstall test vectors")
    crypto = source["crypto"]
    output.mkdir(parents=True, exist_ok=False)
    envelope = bytes.fromhex(crypto["manifest"]["envelope"])
    plan = json.loads(envelope.split(b"\n", 5)[5][:-64])
    image, = (f for f in plan["files"] if f["target_partition"] == "boot")
    module, = (f for f in plan["files"] if f["role"] == "module")
    plan["files"] = [image, module]
    original_serial = bytes.fromhex(crypto["board_serial_utf8"])
    serial = serial if serial is not None else original_serial
    if not 1 <= len(serial) <= 255 or b"\0" in serial:
        raise ValueError("invalid fixture board serial")
    stage_key, wrap_key = fixture_keys(crypto, serial)
    if serial != original_serial:
        envelope = bytes.fromhex(image["wrapped_cek"])
        nonce = os.urandom(12)
        info = b"AUXCEK1" + uuid.UUID(plan["install_id"]).bytes + bytes.fromhex(image["artifact_id"])
        original = bytes.fromhex(crypto["hkdf"]["cek_wrap"]["okm"])
        cek = ChaCha20Poly1305(original).decrypt(envelope[:12], envelope[12:], info)
        image["wrapped_cek"] = (nonce + ChaCha20Poly1305(wrap_key).encrypt(nonce, cek, info)).hex()
    chunk = crypto["chunked"]
    shutil.copyfile(vectors.parent / chunk["file"], output / image["name"])

    wasm = output / "write.wasm"
    subprocess.run(["clang", "--target=wasm32", "-Os", "-nostdlib", "-I", str(include),
                    "-Wl,--no-entry,--strip-all,--export=aux_install_main,--export-memory",
                    "-Wl,--initial-memory=65536",
                    "-Wl,--max-memory=16777216",
                    "-Wl,-z,stack-size=16384",
                    str(HERE / "write.c"), "-o", str(wasm)], check=True)
    plain = wasm.read_bytes()
    wasm.unlink()
    nonce, artifact = os.urandom(12), os.urandom(16)
    sealed = nonce + ChaCha20Poly1305(stage_key).encrypt(nonce, plain, b"AUXSEAL1\x02" + artifact)
    (output / module["name"]).write_bytes(sealed)
    image_sha256 = hashlib.sha256(plain).hexdigest()
    module.update(artifact_id=artifact.hex(), plain_size=len(plain), image_sha256=image_sha256,
                  partition_bytes=len(plain), partition_sha256=image_sha256,
                  cipher_size=len(sealed), cipher_sha256=hashlib.sha256(sealed).hexdigest())
    body = json.dumps(plan, separators=(",", ":")).encode()
    key = crypto["test_keys"]["manifest"]
    version = crypto["manifest"]["version"] + 1
    signed = f"AUXINSTALL1\n{key['key_id']}\n{version}\n{len(body)}\n64\n".encode() + body
    signer = Ed25519PrivateKey.from_private_bytes(bytes.fromhex(key["seed"]))
    manifest = signed + signer.sign(signed)
    (output / "AUXINSTALL1.manifest").write_bytes(manifest)
    # The same plan signed again with the next version, to install over the first one.
    signed = f"AUXINSTALL1\n{key['key_id']}\n{version + 1}\n{len(body)}\n64\n".encode() + body
    (output / "newer.manifest").write_bytes(signed + signer.sign(signed))
    # The board booted slot B after an install that started on A: B is the recorded target.
    (output / "bound-journal.auxj").write_bytes(
        interrupted_journal(plan["install_id"], version, manifest, "a", "b"))
    (output / "manifest.pub").write_bytes(bytes.fromhex(key["public"]))
    (output / "report.key").write_bytes(bytes.fromhex(crypto["attest"]["test_report_key"]))
    (output / "wrap").write_bytes(wrap_key)
    (output / "stage").write_bytes(stage_key)

    disk = output / "seed.raw"
    with disk.open("xb") as stream:
        stream.truncate(32 * MIB)
    # sfdisk sizes and starts below are 512-byte LBAs in the disposable image.
    layout = ('label: gpt\nunit: sectors\n'
              'start=2048,size=8192,name=boot_a,attrs="48 49 50 54"\n'
              'start=10240,size=8192,name=boot_b,attrs="49 54"\n'
              'start=18432,size=2048,name=misc\n'
              'start=20480,size=2048,name=metadata\n'
              'start=22528,size=16384,name=userdata\n'
              'start=40960,size=8192,name=auxos_meta,'
              'type=79d566d7-2ee7-4eeb-b3f8-3c6f404417a0\n')
    subprocess.run(["sfdisk", "--quiet", "--no-reread", str(disk)], input=layout.encode(), check=True)
    subprocess.run(["mkfs.ext4", "-q", "-F", "-O",
                    "^has_journal,^metadata_csum,^dir_nlink,^orphan_file",
                    "-E", "offset=20971520", str(disk), "1024"], check=True)
    missing_disk = output / "missing-meta.raw"
    with missing_disk.open("xb") as stream:
        stream.truncate(32 * MIB)
    missing_layout = ('label: gpt\nunit: sectors\n'
                      'start=2048,size=8192,name=boot_a,attrs="48 49 50 54"\n'
                      'start=10240,size=8192,name=boot_b,attrs="49 54"\n'
                      'start=18432,size=2048,name=misc\n'
                      'start=20480,size=2048,name=metadata\n'
                      'start=22528,size=16384,name=userdata\n')
    subprocess.run(["sfdisk", "--quiet", "--no-reread", str(missing_disk)],
                   input=missing_layout.encode(), check=True)
    removable_disk = output / "removable-meta.raw"
    with removable_disk.open("xb") as stream:
        stream.truncate(8 * MIB)
    removable_layout = ('label: gpt\nunit: sectors\n'
                        'start=2048,size=8192,name=auxos_meta,'
                        'type=79d566d7-2ee7-4eeb-b3f8-3c6f404417a0\n')
    subprocess.run(["sfdisk", "--quiet", "--no-reread", str(removable_disk)],
                   input=removable_layout.encode(), check=True)
    subprocess.run(["mkfs.ext4", "-q", "-F", "-O",
                    "^has_journal,^metadata_csum,^dir_nlink,^orphan_file",
                    "-E", "offset=1048576", str(removable_disk), "1024"], check=True)
    digest = hashlib.sha256()
    for index, length in enumerate(chunk["plain_sizes"]):
        block = bytes((i + index) % 251 for i in range(251))
        digest.update((block * ((length + 250) // 251))[:length])
    case = dict(disk=disk.name, interrupt_file=image["name"],
                missing_metadata_disk=missing_disk.name,
                removable_metadata_disk=removable_disk.name,
                offsets=dict(a=2048 * 512, b=10240 * 512),
                size=image["plain_size"], sha256=digest.hexdigest(),
                board_serial=serial.decode(), journal="bound-journal.auxj")
    case["test_attestation"] = dict(test_report_key=crypto["attest"]["test_report_key"],
                                    board_serial_sha256=hashlib.sha256(serial).hexdigest())
    (output / "case.json").write_text(json.dumps(case, indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--vectors", type=Path,
                        default=TOP / "user/libauxinstall/tests/vectors.json")
    parser.add_argument("--include", type=Path, default=TOP / "include")
    parser.add_argument("--serial", help="override the board serial for a QEMU fixture")
    args = parser.parse_args()
    prepare(args.output, args.vectors, args.include,
            args.serial.encode() if args.serial is not None else None)

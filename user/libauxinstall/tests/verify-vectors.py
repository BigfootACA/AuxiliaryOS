#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Verify R1 wire vectors using cryptography. Fixture secrets are test only."""
import argparse
import hashlib
import hmac
import json
import pathlib
import re
import struct
import subprocess
import uuid

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

ROOT = pathlib.Path(__file__).resolve().parent
CHUNK = 1 << 20


def compact(value):
    return json.dumps(value, separators=(",", ":")).encode()


def artifact_plain(index, length):
    return (bytes((i + index) % 251 for i in range(251)) *
            ((length + 250) // 251))[:length]


def reference():
    release_key = bytes(range(32))
    serial = "test-測試".encode()
    iid = uuid.UUID("00112233-4455-6677-8899-aabbccddeeff")
    aids = [bytes(range(start, start + 16)) for start in (32, 48, 64, 80, 96, 112)]
    ceks = [bytes(range(start, start + 32)) for start in (64, 96)]
    private = [Ed25519PrivateKey.from_private_bytes(bytes(range(start, start + 32)))
               for start in (128, 160)]
    public = [key.public_key().public_bytes_raw() for key in private]
    kids = [hashlib.sha256(key).digest()[:8] for key in public]

    def derive(label):
        info = label + struct.pack(">H", len(serial)) + serial
        key = HKDF(algorithm=hashes.SHA512(), length=32, salt=iid.bytes,
                   info=info).derive(release_key)
        return key, {"info": info.hex(), "okm": key.hex()}

    stage_key, stage_kdf = derive(b"AUXOS-STAGE2-v1")
    wrap_key, wrap_kdf = derive(b"AUXOS-CEK-WRAP-v1")

    wraps = []
    for i, cek in enumerate(ceks):
        nonce = bytes(range(i * 12, i * 12 + 12))
        ad = b"AUXCEK1" + iid.bytes + aids[i]
        aead = ChaCha20Poly1305(wrap_key)
        cipher = aead.encrypt(nonce, cek, ad)
        assert aead.decrypt(nonce, cipher, ad) == cek
        wraps.append(nonce + cipher)
    assert wraps[0][:12] != wraps[1][:12]

    seals = []
    for i, plain in enumerate((b"stage2 ramdisk fixture", b"module fixture"), 1):
        nonce = bytes(range(i * 12 + 24, i * 12 + 36))
        ad = b"AUXSEAL1" + bytes([i]) + aids[i + 1]
        aead = ChaCha20Poly1305(stage_key)
        cipher = aead.encrypt(nonce, plain, ad)
        assert aead.decrypt(nonce, cipher, ad) == plain
        seals.append({"kind": i, "artifact_id": aids[i + 1].hex(),
                      "plain": plain.hex(), "sealed": (nonce + cipher).hex()})

    chunk_lengths = [CHUNK, CHUNK, 37]
    total = sum(chunk_lengths)
    chunks = []
    for i, length in enumerate(chunk_lengths):
        nonce = struct.pack(">IQ", 0, i)
        ad = b"AUXCHK1" + aids[0] + struct.pack(">QQB", total, i, i == 2)
        aead = ChaCha20Poly1305(ceks[0])
        plain = artifact_plain(i, length)
        cipher = aead.encrypt(nonce, plain, ad)
        assert aead.decrypt(nonce, cipher, ad) == plain
        chunks.append(cipher)
    cipher_file = b"".join(chunks)
    empty = ChaCha20Poly1305(ceks[1]).encrypt(
        bytes(12), b"", b"AUXCHK1" + aids[1] + struct.pack(">QQB", 0, 0, 1))

    def make_hashtree(lengths):
        parts = [artifact_plain(i, length) for i, length in enumerate(lengths)]
        leaves = [hashlib.sha256(b"\0" + part).digest() for part in parts]
        level = leaves
        while len(level) > 1:
            level = [hashlib.sha256(b"\1" + level[i] + level[i + 1]).digest()
                     if i + 1 < len(level) else level[i]
                     for i in range(0, len(level), 2)]
        tree = b"AUXHTREE1" + struct.pack(">IQI", CHUNK, sum(lengths), len(leaves))
        tree += b"".join(leaves)
        return b"".join(parts), tree, {
            "plain_sizes": lengths, "plain_generator": "byte[j] = (j + leaf_index) % 251",
            "root": level[0].hex(), "tree": tree.hex(),
        }

    _, _, single_leaf = make_hashtree([37])
    windows, windows_tree, three_leaves = make_hashtree(chunk_lengths)

    def file_entry(i, role, name, kind, plain, data, target):
        raw_target = role in ("boot-image", "partition-image") and bool(target)
        partition_bytes = len(plain) + 4096 if raw_target else len(plain)
        partition = plain + bytes(partition_bytes - len(plain))
        return dict(artifact_id=aids[i].hex(), role=role, name=name, kind=kind,
                    plain_size=len(plain), cipher_size=len(data),
                    cipher_sha256=hashlib.sha256(data).hexdigest(),
                    wrapped_cek=wraps[i].hex() if kind == "chunked" else "",
                    target_partition=target,
                    image_sha256=hashlib.sha256(plain).hexdigest(),
                    partition_bytes=partition_bytes,
                    partition_sha256=hashlib.sha256(partition).hexdigest(),
                    plain_chunk_sha256=[])

    boot = b"".join(artifact_plain(i, length)
                     for i, length in enumerate(chunk_lengths))
    empty_plain = b""
    module_plain = bytes.fromhex(seals[1]["plain"])

    release = "test-release"
    files = [file_entry(0, "boot-image", "boot.img.enc", "chunked", boot,
                        cipher_file, "boot"),
             file_entry(1, "driver-pack", "empty.enc", "chunked", empty_plain,
                        empty, ""),
             file_entry(3, "module", "installer.sealed", "sealed", module_plain,
                        bytes.fromhex(seals[1]["sealed"]), ""),
             file_entry(4, "windows-image", "install.wim", "plain", windows,
                        windows, ""),
             file_entry(5, "hash-tree", "install.wim.hashtree", "plain",
                        windows_tree, windows_tree, "")]
    partition = dict(files[0], artifact_id=bytes(range(176, 192)).hex(),
                     role="partition-image", name="system.img.enc",
                     target_partition="system")
    files[3]["hashtree"] = {"name": files[4]["name"], "leaf_size": CHUNK,
                            "root": three_leaves["root"]}
    def envelope(entries):
        manifest = compact(dict(version=1, install_id=str(iid), release_id=release,
                                plan=dict(windows_target_bytes=0, userdata_mode="keep",
                                          default_boot="auxiliaryos"), files=entries))
        return signed_envelope(manifest)

    orphan = [entry for entry in files if entry["role"] != "windows-image"]
    overlap = dict(files[3], plain_chunk_sha256=[bytes(32).hex()] * len(chunk_lengths))
    missing = dict(files[0])
    del missing["image_sha256"]
    wrong_order = {}
    for key, value in files[0].items():
        if key == "image_sha256":
            continue
        wrong_order[key] = value
        if key == "target_partition":
            wrong_order["partition_bytes"] = files[0]["partition_bytes"]
            wrong_order["image_sha256"] = files[0]["image_sha256"]
    too_small = dict(files[0], partition_bytes=files[0]["plain_size"] - 1)
    nonraw_partition = dict(files[1], partition_bytes=1)
    windows_target = dict(files[3], target_partition="windows")
    nonraw_target = dict(files[1], target_partition="system")
    raw_same_size = dict(files[0], partition_bytes=files[0]["plain_size"])
    ram_image = dict(files[0], role="ram-image")
    no_tree = dict(files[3], plain_chunk_sha256=[
        hashlib.sha256(artifact_plain(i, length)).hexdigest()
        for i, length in enumerate(chunk_lengths)])
    del no_tree["hashtree"]
    plain_over_1m_size = CHUNK + 1
    plain_over_1m_hash = hashlib.sha256(
        b"plain-over-1m" + struct.pack(">Q", plain_over_1m_size)).hexdigest()
    plain_over_1m = dict(
        files[1], role="local-file", name="large.plain", kind="plain",
        plain_size=plain_over_1m_size, cipher_size=plain_over_1m_size,
        cipher_sha256=plain_over_1m_hash, wrapped_cek="",
        image_sha256=plain_over_1m_hash, partition_bytes=plain_over_1m_size,
        partition_sha256=plain_over_1m_hash, plain_chunk_sha256=[])
    chunked_over_size = 16 * 1024 * 1024 + 1
    chunked_over_count = (chunked_over_size + CHUNK - 1) // CHUNK
    chunked_over_cipher_size = chunked_over_size + chunked_over_count * 16
    chunked_over_hash = hashlib.sha256(
        b"chunked-over-16m" + struct.pack(">Q", chunked_over_size)).hexdigest()
    chunked_over = dict(
        files[1], role="driver-pack", name="large.chunked", kind="chunked",
        plain_size=chunked_over_size, cipher_size=chunked_over_cipher_size,
        cipher_sha256=chunked_over_hash,
        image_sha256=chunked_over_hash, partition_bytes=chunked_over_size,
        partition_sha256=chunked_over_hash, plain_chunk_sha256=[])

    def boundary_manifest(leaves):
        data_size = (leaves - 1) * CHUNK + 1
        tree_size = 25 + leaves * 32
        data = dict(files[3], name="large.wim", plain_size=data_size,
                    cipher_size=data_size,
                    cipher_sha256=hashlib.sha256(
                        b"cipher" + struct.pack(">Q", data_size)).hexdigest(),
                    image_sha256=hashlib.sha256(
                        b"image" + struct.pack(">Q", data_size)).hexdigest(),
                    partition_bytes=data_size,
                    partition_sha256=hashlib.sha256(
                        b"image" + struct.pack(">Q", data_size)).hexdigest(),
                    plain_chunk_sha256=[])
        tree = dict(files[4], name="large.wim.hashtree", plain_size=tree_size,
                    cipher_size=tree_size,
                    cipher_sha256=hashlib.sha256(
                        b"tree" + struct.pack(">Q", tree_size)).hexdigest(),
                    image_sha256=hashlib.sha256(
                        b"tree-image" + struct.pack(">Q", tree_size)).hexdigest(),
                    partition_bytes=tree_size,
                    partition_sha256=hashlib.sha256(
                        b"tree-image" + struct.pack(">Q", tree_size)).hexdigest())
        data["hashtree"] = {"name": tree["name"], "leaf_size": CHUNK,
                             "root": bytes(32).hex()}
        return files[:3] + [data, tree], data_size, tree_size

    max_tree_leaves = (16 * 1024 * 1024 - 25) // 32
    under_tree, under_data_size, under_tree_size = boundary_manifest(max_tree_leaves)
    over_tree, over_data_size, over_tree_size = boundary_manifest(max_tree_leaves + 1)

    def signed_envelope(body):
        signed = b"AUXINSTALL1\n" + kids[1].hex().encode()
        signed += b"\n7\n%d\n64\n" % len(body) + body
        sig = private[1].sign(signed)
        private[1].public_key().verify(sig, signed)
        return (signed + sig).hex()

    def limit_envelope(size):
        return signed_envelope(b"{" + b" " * (size - 2) + b"}")

    def tlv(kind, data):
        return struct.pack(">HH", kind, len(data)) + data

    expires = 1795300000
    def binding(kind, expiry, rollback_index):
        assert (kind == 2) == (expiry == (1 << 64) - 1)
        fields = (b"\x00\x01", kids[0], serial, iid.bytes, release.encode(),
                  struct.pack(">Q", expiry),
                  hashlib.sha256(bytes.fromhex(seals[0]["sealed"])).digest(),
                  bytes([kind]), aids[2], struct.pack(">Q", rollback_index))
        signed = b"AUXBIND1" + b"".join(tlv(i, value) for i, value in enumerate(fields, 1))
        sig = private[0].sign(signed)
        private[0].public_key().verify(sig, signed)
        return (signed + sig).hex()

    report_key = bytes(range(192, 224))
    board_digest = hashlib.sha256(serial).digest()
    attest = []
    for phase, code, journal_seq, seq in ((1, 0, 0, 2), (2, 7, 23, 24)):
        data = (b"AUXATTEST1" + bytes([phase]) + iid.bytes + board_digest +
                struct.pack(">iQQ", code, journal_seq, seq))
        attest.append({
            "input": data.hex(),
            "phase_code": phase,
            "install_id": str(iid),
            "board_serial_sha256": board_digest.hex(),
            "result_code": code,
            "journal_seq": journal_seq,
            "seq": seq,
            "expected_mac": hmac.digest(report_key, data, "sha256").hex(),
            "event": {
                "v": 1, "t": "attest", "phase": ("preflight", "result")[phase - 1],
                "seq": seq, "install_id": str(iid), "board_serial_sha256": board_digest.hex(),
                "result_code": code, "journal_seq": journal_seq,
                "mac": hmac.digest(report_key, data, "sha256").hex(),
            },
        })
    return {
        "install_id": str(iid), "board_serial_utf8": serial.hex(),
        "release_key": release_key.hex(),
        "attest": {"report_key": report_key.hex(), "test_report_key": report_key.hex(),
                   "cases": attest},
        "hashtrees": {"one_leaf": single_leaf, "three_leaves": three_leaves},
        "hkdf": {"salt": iid.hex, "stage2": stage_kdf, "cek_wrap": wrap_kdf},
        "test_keys": {
            name: {"seed": key.private_bytes_raw().hex(), "public": pub.hex(),
                   "key_id": kid.hex()}
            for name, key, pub, kid in zip(("binding", "manifest"), private, public, kids)
        },
        "cek_wrap": [
            {"artifact_id": aid.hex(), "cek": cek.hex(), "wrapped": wrap.hex()}
            for aid, cek, wrap in zip(aids, ceks, wraps)
        ],
        "seals": seals,
        "chunked": {
            "file": "chunks.aead", "artifact_id": aids[0].hex(),
            "plain_generator": "byte[j] = (j + chunk_index) % 251",
            "plain_sizes": chunk_lengths, "cipher_sha256": files[0]["cipher_sha256"],
            "chunk_sha256": [hashlib.sha256(chunk).hexdigest() for chunk in chunks],
            "empty_chunk": {"artifact_id": aids[1].hex(), "cek": ceks[1].hex(),
                            "cipher": empty.hex()},
        },
        "binding": {"record": binding(1, expires, 4), "expires": expires,
                    "rollback_index": 4,
                    "persistent_record": binding(2, (1 << 64) - 1, 4),
                    "persistent_low_record": binding(2, (1 << 64) - 1, 3)},
        "manifest": {
            "envelope": envelope(files), "version": 7,
            "partition_image": envelope([partition]),
            "orphan_tree": envelope(orphan),
            "overlapping_tree": envelope(files[:3] + [overlap, files[4]]),
            "missing_partition_fields": envelope([missing] + files[1:]),
            "wrong_partition_field_order": envelope([wrong_order] + files[1:]),
            "partition_bytes_too_small": envelope([too_small] + files[1:]),
            "nonraw_partition_metadata": envelope([files[0], nonraw_partition] + files[2:]),
            "windows_target_partition": envelope(files[:3] + [windows_target, files[4]]),
            "nonraw_target_partition": envelope([files[0], nonraw_target] + files[2:]),
            "raw_same_size_digest": envelope([raw_same_size] + files[1:]),
            "ram_image_role": envelope([ram_image] + files[1:]),
            "large_plain_without_tree": envelope(files[:3] + [no_tree, files[4]]),
		    "plain_over_1m_without_tree": envelope([files[0], plain_over_1m]),
		    "chunked_over_16m": envelope([files[0], chunked_over]),
            "hashtree_16m_under": envelope(under_tree),
            "hashtree_16m_over": envelope(over_tree),
            "manifest_limit_under": limit_envelope(256 * 1024),
            "manifest_limit_over": limit_envelope(256 * 1024 + 1),
            "hashtree_limits": {
                "max_bytes": 16 * 1024 * 1024,
                "under_bytes": under_tree_size,
                "over_bytes": over_tree_size,
                "under_data_bytes": under_data_size,
                "over_data_bytes": over_data_size,
            },
            "version_policy": {
                "new_floor_allows": 6, "new_floor_rejects": 7,
                "resume": {"install_id": str(iid), "version": 7, "floor": 7},
                "floor_record": (b"AUXFLOOR" + struct.pack(">Q", 7) +
                                 hashlib.sha256(b"AUXFLOOR" + struct.pack(">Q", 7)).digest()).hex(),
            },
        },
    }, cipher_file


def provider_vectors(frames):
    expected = {
        "hello": (1, 0, 0), "hello_reply": (2, 1, 0), "files": (3, 0, 0),
        "open": (4, 0, 7), "read": (6, 0, 7), "read_reply_more": (7, 3, 7),
        "read_reply_last": (7, 1, 7), "error": (32767, 1, 7),
    }
    assert set(frames) == set(expected)
    bodies = {}
    for name, header in expected.items():
        msg = bytes.fromhex(frames[name])
        magic, kind, flags, rid, length = struct.unpack_from("<4sHHII", msg)
        assert magic == b"AUXP" and (kind, flags, rid) == header
        assert length == len(msg) - 16
        bodies[name] = msg[16:]
    assert bodies["hello"] == bodies["hello_reply"] == struct.pack("<HHIQ", 1, 0, CHUNK, 7)
    advert = json.loads(bodies["files"])["files"][0]
    assert advert["name"] == "AUXINSTALL1.manifest" and advert["kind"] == "plain"
    assert re.fullmatch("[0-9a-f]{64}", advert["cipher_sha256"])
    assert bodies["open"] == struct.pack("<I", 1) + b"AUXINSTALL1.manifest"
    assert bodies["read"] == struct.pack("<QQI", 0x1122334455667788, 0, 10)
    assert bodies["read_reply_more"] + bodies["read_reply_last"] == b"AUXINSTALL"
    assert bodies["error"] == struct.pack("<I", 9) + b"missing"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--regenerate", action="store_true")
    parser.add_argument("--c-check", type=pathlib.Path)
    args = parser.parse_args()
    path = ROOT / "vectors.json"
    vectors = json.loads(path.read_text())
    assert vectors["test_only"] is True
    provider_vectors(vectors["provider_frames"])
    expected, chunks = reference()
    fixture = ROOT / expected["chunked"]["file"]
    if args.regenerate:
        vectors["crypto"] = expected
        path.write_text(json.dumps(vectors, indent=2) + "\n")
        fixture.write_bytes(chunks)
    assert vectors["crypto"] == expected
    assert fixture.read_bytes() == chunks
    if args.c_check:
        subprocess.run([args.c_check.resolve(), fixture], check=True)
    print("Python verified provider, crypto, binding, manifest, hash trees and attestations")


if __name__ == "__main__":
    main()

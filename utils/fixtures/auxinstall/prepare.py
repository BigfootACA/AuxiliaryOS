#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Build a disposable signed write fixture from libauxinstall's test-only vectors."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305


HERE = Path(__file__).resolve().parent
TOP = HERE.parents[2]
MIB = 1 << 20


def prepare(output, vectors, include):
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
    chunk = crypto["chunked"]
    shutil.copyfile(vectors.parent / chunk["file"], output / image["name"])

    wasm = output / "write.wasm"
    subprocess.run(["clang", "--target=wasm32", "-Os", "-nostdlib", "-I", str(include),
                    "-Wl,--no-entry,--strip-all,--export=aux_install_main,--export-memory,--export=__heap_base,--export=__data_end,--initial-memory=65536",
                    str(HERE / "write.c"), "-o", str(wasm)], check=True)
    plain = wasm.read_bytes()
    wasm.unlink()
    key = bytes.fromhex(crypto["hkdf"]["stage2"]["okm"])
    nonce, artifact = os.urandom(12), os.urandom(16)
    sealed = nonce + ChaCha20Poly1305(key).encrypt(nonce, plain, b"AUXSEAL1\x02" + artifact)
    (output / module["name"]).write_bytes(sealed)
    module.update(artifact_id=artifact.hex(), plain_size=len(plain), cipher_size=len(sealed),
                  cipher_sha256=hashlib.sha256(sealed).hexdigest())
    body = json.dumps(plan, separators=(",", ":")).encode()
    key = crypto["test_keys"]["manifest"]
    version = crypto["manifest"]["version"] + 1
    signed = f"AUXINSTALL1\n{key['key_id']}\n{version}\n{len(body)}\n64\n".encode() + body
    signer = Ed25519PrivateKey.from_private_bytes(bytes.fromhex(key["seed"]))
    (output / "AUXINSTALL1.manifest").write_bytes(signed + signer.sign(signed))

    disk = output / "seed.raw"
    with disk.open("xb") as stream:
        stream.truncate(32 * MIB)
    # sfdisk sizes and starts below are 512-byte LBAs in the disposable image.
    layout = ('label: gpt\nunit: sectors\n'
              'start=2048,size=8192,name=boot_a,attrs="48 49 50 54"\n'
              'start=10240,size=8192,name=boot_b,attrs="49 54"\n'
              'start=18432,size=2048,name=misc\n'
              'start=20480,size=2048,name=metadata\n'
              'start=22528,size=16384,name=userdata\n')
    subprocess.run(["sfdisk", "--quiet", "--no-reread", str(disk)], input=layout.encode(), check=True)
    digest = hashlib.sha256()
    for index, length in enumerate(chunk["plain_sizes"]):
        block = bytes((i + index) % 251 for i in range(251))
        digest.update((block * ((length + 250) // 251))[:length])
    case = dict(disk=disk.name, interrupt_file=image["name"], offset=10240 * 512,
                size=image["plain_size"], sha256=digest.hexdigest())
    serial = bytes.fromhex(crypto["board_serial_utf8"])
    case["test_attestation"] = dict(test_report_key=crypto["attest"]["test_report_key"],
                                    board_serial_sha256=hashlib.sha256(serial).hexdigest())
    (output / "case.json").write_text(json.dumps(case, indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--vectors", type=Path,
                        default=TOP / "user/libauxinstall/tests/vectors.json")
    parser.add_argument("--include", type=Path, default=TOP / "include")
    args = parser.parse_args()
    prepare(args.output, args.vectors, args.include)

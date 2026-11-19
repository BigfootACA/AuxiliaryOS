#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Build a guest test input with the production host signer."""
import pathlib
import subprocess
import sys
import tempfile

signer, manifest, output = map(pathlib.Path, sys.argv[1:])
with tempfile.TemporaryDirectory(dir=output.parent) as temporary:
    root = pathlib.Path(temporary)
    key, signed = root / "private.pem", root / "signed"
    subprocess.run(["openssl", "genpkey", "-algorithm", "EC", "-pkeyopt",
                    "ec_paramgen_curve:P-256", "-out", key], check=True)
    public = subprocess.check_output(["openssl", "pkey", "-in", key, "-pubout"])
    subprocess.run([sys.executable, signer, manifest, key, "test-key", "7", signed],
                   check=True)
    header = root / "vector.h"
    with header.open("w") as stream:
        for name, value in [("signed_envelope", signed.read_bytes()),
                            ("test_key", public + b"\0")]:
            print(f"static const unsigned char {name}[] = {{", file=stream)
            for at in range(0, len(value), 16):
                print("    " + ", ".join(map(str, value[at:at+16])) + ",", file=stream)
            print("};", file=stream)
    header.replace(output)

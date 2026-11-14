#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Build and sign the Telegram Bot package fixtures.

The private key of the fixtures never enters the tree: pass its path with
--key. The public key of the fixtures is fixtures/telegram-bot.pem and the
key identifier is telegram-bot.

Three packages are built: the bot itself, whose manifest asks for the
network, a probe without it, whose manifest does not ask for anything, and
a probe that asks for the network without a grant of the system.
"""

import argparse
import hashlib
import pathlib
import stat
import struct
import subprocess
import zipfile


KEY_ID = "telegram-bot"
HERE = pathlib.Path(__file__).parent
SOURCE = HERE / "telegram-bot"
NOPERM_SOURCE = HERE / "telegram-bot-noperm"
NOGRANT_SOURCE = HERE / "telegram-bot-nogrant"
FIXTURE = HERE / "fixtures" / "telegram-bot.zip"
NOPERM_FIXTURE = HERE / "fixtures" / "telegram-bot-noperm.zip"
NOGRANT_FIXTURE = HERE / "fixtures" / "telegram-bot-nogrant.zip"


def entries(source, extra=()):
    for path in sorted(source.rglob("*")):
        name = path.relative_to(source).as_posix()
        if path.is_dir():
            yield name + "/", b"", True
        elif path.is_file():
            yield name, path.read_bytes(), False
    for name, data in extra:
        yield name, data, False


def build(source, fixture, extra=()):
    with zipfile.ZipFile(fixture, "w") as package:
        for name, data, directory in entries(source, extra):
            entry = zipfile.ZipInfo(name)
            entry.create_system = 3
            mode = stat.S_IFDIR | 0o755 if directory else stat.S_IFREG | 0o644
            entry.external_attr = (mode << 16) | (0x10 if directory else 0)
            # Empty directory entries are stored, not deflated: the reader
            # of the service takes an empty deflate stream for a failure.
            entry.compress_type = (
                zipfile.ZIP_STORED if directory else zipfile.ZIP_DEFLATED
            )
            package.writestr(entry, data)


def sign(fixture, key):
    with zipfile.ZipFile(fixture) as package:
        transcript = bytearray(b"AUXPKG1\n")
        for entry in package.infolist():
            name = entry.filename.encode("ascii")
            data = package.read(entry)
            transcript += struct.pack("<IIQ", len(name), entry.external_attr, len(data))
            transcript += name + hashlib.sha256(data).digest()
        signature = subprocess.run(
            ["openssl", "dgst", "-sha256", "-sign", str(key)],
            input=transcript, capture_output=True, check=True,
        ).stdout
    with zipfile.ZipFile(fixture, "a") as package:
        package.comment = (
            b"AUXPKG1\n" + KEY_ID.encode("ascii") + b"\n"
            + signature.hex().encode("ascii") + b"\n"
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--key", type=pathlib.Path, required=True)
    args = parser.parse_args()
    probe = (SOURCE / "src" / "probe.lua").read_bytes()
    reader = (SOURCE / "src" / "json.lua").read_bytes()
    build(SOURCE, FIXTURE)
    build(NOPERM_SOURCE, NOPERM_FIXTURE,
          extra=(("src/probe.lua", probe), ("src/json.lua", reader)))
    build(NOGRANT_SOURCE, NOGRANT_FIXTURE,
          extra=(("src/probe.lua", probe), ("src/json.lua", reader)))
    sign(FIXTURE, args.key)
    sign(NOPERM_FIXTURE, args.key)
    sign(NOGRANT_FIXTURE, args.key)
    print(FIXTURE)
    print(NOPERM_FIXTURE)
    print(NOGRANT_FIXTURE)


if __name__ == "__main__":
    main()

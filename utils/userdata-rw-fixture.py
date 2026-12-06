#!/usr/bin/env python3
"""Build and validate the public P0 userdata encryption fixture."""

import argparse
import struct
import sys
from pathlib import Path


MAGIC = b"URW1"
POLICY = bytes((2, 1, 4, 0x08, 12, 0, 0, 0)) + bytes(range(0x30, 0x40))
CONTEXT = POLICY + bytes(range(0x40, 0x50))
DM_PARAMS = (
    b"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,"
    b"dun_start=7,wrappedkey=1,skip=1"
)


def make_fixture():
    header = struct.pack("<4sIII", MAGIC, len(POLICY), len(CONTEXT),
                         len(DM_PARAMS))
    return header + POLICY + CONTEXT + DM_PARAMS


def parse_number(value):
    if not value or value.startswith("-"):
        raise ValueError("unsigned number expected")
    try:
        number = int(value, 0)
    except ValueError as error:
        raise ValueError("invalid number") from error
    if not 0 <= number < 1 << 64:
        raise ValueError("number out of range")
    return number


def validate_dm(value):
    fields = value.decode("ascii").split(",")
    names = ("cipher", "iv_offset", "sector_size", "dun_start",
             "wrappedkey", "skip")
    if len(fields) != len(names):
        raise ValueError("wrong dm field count")
    parsed = {}
    for field, name in zip(fields, names):
        key, separator, item = field.partition("=")
        if not separator or key != name or not item:
            raise ValueError("malformed dm field")
        parsed[name] = item
    if parsed["cipher"] != "aes-256-xts":
        raise ValueError("unsupported dm cipher")
    parse_number(parsed["iv_offset"])
    if parse_number(parsed["sector_size"]) not in (512, 1024, 2048, 4096):
        raise ValueError("unsupported dm sector size")
    parse_number(parsed["dun_start"])
    if parsed["wrappedkey"] not in ("0", "1"):
        raise ValueError("invalid wrapped-key flag")
    if parsed["skip"] not in ("0", "1"):
        raise ValueError("invalid skip flag")


def validate(data):
    if len(data) < 16:
        raise ValueError("truncated fixture header")
    magic, policy_size, context_size, dm_size = struct.unpack_from(
        "<4sIII", data)
    if magic != MAGIC or (policy_size, context_size, dm_size) != (24, 40,
                                                                   len(DM_PARAMS)):
        raise ValueError("invalid fixture header")
    end = 16 + policy_size + context_size + dm_size
    if end != len(data):
        raise ValueError("fixture length does not match header")
    policy = data[16:40]
    context = data[40:80]
    if policy[0] != 2 or policy[1:4] != bytes((1, 4, 0x08)):
        raise ValueError("unsupported policy frame")
    if context[:24] != policy or context[0] != 2:
        raise ValueError("context does not carry the policy")
    validate_dm(data[80:])


def main(argv):
    parser = argparse.ArgumentParser()
    parser.add_argument("command", choices=("generate", "check"))
    parser.add_argument("path", type=Path)
    args = parser.parse_args(argv)
    if args.command == "generate":
        args.path.write_bytes(make_fixture())
        return 0
    validate(args.path.read_bytes())
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except (OSError, ValueError) as error:
        print(f"userdata-rw-fixture: {error}", file=sys.stderr)
        raise SystemExit(1)

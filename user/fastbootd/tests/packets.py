#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Fastboot v1 wire transcripts for the guest's offline super fixture."""
import pathlib
import struct
import sys

root = pathlib.Path(sys.argv[1])


def frame(data):
    return struct.pack(">Q", len(data)) + data


def session(name, exchanges, version=b"FB01", tail=b""):
    wire = version + b"".join(frame(cmd) for cmd, _ in exchanges) + tail
    reply = b"FB01" + b"".join(frame(reply) for _, reply in exchanges)
    (root / (name + ".in")).write_bytes(wire)
    (root / (name + ".out")).write_bytes(reply)


create = b"create-logical-partition:"
resize = b"resize-logical-partition:"
delete = b"delete-logical-partition:"
size = b"getvar:partition-size:"
logical = b"getvar:is-logical:"
invalid = b"FAILinvalid command"
failed = b"FAILpartition operation failed"
denied = b"FAILread-only session"
session("readonly", [
    (b"getvar:version", b"OKAY0.4"),
    (b"getvar:is-userspace", b"OKAYyes"),
    (b"getvar:current-slot", b"OKAYb"),
    (logical + b"absent", b"OKAYno"),
    (b"getvar:has-slot:absent", b"OKAYno"),
    (create + b"denied:4096", denied),
    (resize + b"denied:0", denied),
    (delete + b"denied", denied),
], version=b"FB02")
session("invalid", [
    (b"flash:super", invalid), (b"getvar:unknown", invalid),
    (create + b"../bad:0", invalid), (create + b"x\0y:0", invalid),
    (create + b"x:0:ignored", invalid), (create + b"x:-1", invalid),
    (create + b"x:18446744073709551616", invalid),
    (create + b"x:0x", invalid), (create + b"x_a:0", invalid),
    (create + b"persist:0", failed),
    (create + b"unaligned:1", failed),
    (create + b"oversize:1073741824", failed),
    (logical + b"oversize", b"OKAYno"),
    (resize + b"absent:4096", failed), (delete + b"absent", failed),
])
session("edit", [
    (create + b"scratch_b:0x2000", b"OKAY"),
    (size + b"scratch_b", b"OKAY0x2000"),
    (create + b"scratch_b:0", failed),
    (resize + b"scratch_b:1073741824", failed),
    (size + b"scratch_b", b"OKAY0x2000"),
    (resize + b"scratch_b:4096", b"OKAY"),
    (size + b"scratch_b", b"OKAY0x1000"),
    (logical + b"scratch_b", b"OKAYyes"),
    (b"getvar:has-slot:scratch", b"OKAYyes"),
    (create + b"temporary:0", b"OKAY"),
    (delete + b"temporary", b"OKAY"),
    (logical + b"temporary", b"OKAYno"),
    (size + b"temporary", failed),
])
session("version", [], version=b"FB00")
session("short", [], tail=frame(delete + b"scratch_b")[:-1])
session("header", [], tail=b"\0" * 7)
session("oversized", [], tail=struct.pack(">Q", 2**32 + 1))

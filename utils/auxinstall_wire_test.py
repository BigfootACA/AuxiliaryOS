# SPDX-License-Identifier: LGPL-3.0-or-later
"""Replay a device request stream and compare every host reply byte."""

import asyncio
import hashlib
import io
import struct
from contextlib import ExitStack
from types import SimpleNamespace

from auxinstall_provider import Catalog, HEADER, MANIFEST, Provider, ProviderEOF, compact, frame


def conversation():
    content = bytes(range(256)) * 5
    table = [dict(index=0, name=MANIFEST, role="manifest", kind="plain", size=len(content),
                  cipher_size=len(content), cipher_sha256=hashlib.sha256(content).hexdigest())]
    catalog = SimpleNamespace(files={MANIFEST: (io.BytesIO(content), len(content))}, table=table)
    hello = struct.pack("<HHIQ", 1, 0, 512, 7)
    exchanges = [(frame(1, 0, 0, hello),
                  frame(2, 1, 0, hello) + frame(3, 0, 0, compact({"files": table})))]

    def exchange(op, req, body, responses):
        reply = b"".join(frame(msg, flags, req, payload) for msg, flags, payload in responses)
        exchanges.append((frame(op, 0, req, body), reply))

    handle = struct.pack("<Q", 1)
    exchange(4, 1, struct.pack("<I", 1) + MANIFEST.encode(),
             [(5, 1, struct.pack("<QQI", 1, len(content), 0x301))])
    exchange(8, 2, handle, [(9, 1, struct.pack("<QII", len(content), 0x301, 0))])
    exchange(6, 7, struct.pack("<QQI", 1, 13, 1025),
             [(7, 3, content[13:525]), (7, 3, content[525:1037]), (7, 1, content[1037:1038])])
    exchange(6, 4, struct.pack("<QQI", 1, len(content), 99), [(7, 1, b"")])
    exchange(6, 8, struct.pack("<QQI", 1, len(content) - 1, 2),
             [(0x7fff, 1, struct.pack("<I", 11) + b"read range past EOF")])
    exchange(10, 3, handle, [(11, 1, b"")])
    exchange(8, 5, handle, [(0x7fff, 1, struct.pack("<I", 9) + b"unknown handle")])
    exchange(4, 6, struct.pack("<I", 1) + b"../missing",
             [(0x7fff, 1, struct.pack("<I", 9) + b"missing")])
    return catalog, exchanges


def check_large_manifest_limit(state):
    root = state / "large-manifest"
    root.mkdir(exist_ok=True)
    body = compact({"install_id": "00112233-4455-6677-8899-aabbccddeeff",
                    "files": [], "test_padding": "x" * (70 * 1024)})
    envelope = (b"AUXINSTALL1\n0123456789abcdef\n1\n" + str(len(body)).encode()
                + b"\n64\n" + body + bytes(64))
    (root / MANIFEST).write_bytes(envelope)
    try:
        with ExitStack() as stack:
            catalog = Catalog(root, stack)
            if catalog.manifest != envelope:
                raise ValueError("large manifest changed while cataloging")
    except ValueError as error:
        print(f"FAIL provider catalog accepts a manifest larger than 64 KiB: {error}",
              flush=True)
        return False
    print("PASS provider catalog accepts a manifest larger than 64 KiB", flush=True)
    return True


def frame_count(data):
    offset = 0
    count = 0
    while offset < len(data):
        if len(data) - offset < HEADER.size:
            raise ValueError("truncated expected AUXP frame")
        _, _, _, _, size = HEADER.unpack_from(data, offset)
        offset += HEADER.size + size
        if offset > len(data):
            raise ValueError("truncated expected AUXP payload")
        count += 1
    return count


async def replay(adb, _reconnect):
    large_manifest_ok = check_large_manifest_limit(adb.state)
    catalog, exchanges = conversation()
    request_file = adb.state / "requests"
    request_file.write_bytes(b"".join(request for request, _ in exchanges))
    await asyncio.to_thread(adb.client, "-s", adb.serial, "push", str(request_file), "/tmp/requests")
    commands = [": >/tmp/replies", """read_frames() {
	frames=$1
	while [ "$frames" -gt 0 ]; do
		dd bs=1 count=16 of=/tmp/reply-header 2>/dev/null
		[ "$(wc -c </tmp/reply-header)" -eq 16 ] || return 1
		size=$(od -An -tu4 -j12 -N4 /tmp/reply-header | tr -d '[:space:]')
		cat /tmp/reply-header >>/tmp/replies
		dd bs=1 count="$size" >>/tmp/replies 2>/dev/null
		frames=$((frames - 1))
	done
}"""]
    offset = 0
    for request, reply in exchanges:
        commands.append(f"dd if=/tmp/requests bs=1 skip={offset} count={len(request)} 2>/dev/null")
        commands.append(f"read_frames {frame_count(reply)}")
        offset += len(request)
    async with asyncio.timeout(90), adb.stream("exec:" + "; ".join(commands)) as (reader, writer):
        try:
            await Provider(catalog).serve(reader, writer)
        except ProviderEOF:
            pass
    result = await asyncio.to_thread(adb.client, "-s", adb.serial, "exec-out", "cat /tmp/replies")
    if result.stdout != b"".join(reply for _, reply in exchanges):
        print("FAIL provider rejects READ ranges crossing EOF", flush=True)
        raise ValueError("QEMU provider replay does not match the expected replies")
    print("PASS provider rejects READ ranges crossing EOF", flush=True)
    if not large_manifest_ok:
        raise ValueError("provider catalog rejected a manifest larger than 64 KiB")
    print("PASS QEMU provider handshake, fragmented READ, file EOF, ERROR and transport EOF", flush=True)

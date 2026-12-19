# SPDX-License-Identifier: LGPL-3.0-or-later
"""Host half of docs/auxinstall/provider.md. Files are never modified."""

import asyncio
import hashlib
import json
import os
import re
import struct

HEADER = struct.Struct("<4sHHII")
HELLO = struct.Struct("<HHIQ")
MANIFEST = "AUXINSTALL1.manifest"
FRAME_LIMIT = 64 * 1024
MANIFEST_LIMIT = 256 * 1024
MANIFEST_ENVELOPE_LIMIT = MANIFEST_LIMIT + 128
FILE_MODE = 0x301  # regular, readable, seekable
CHUNK = 1024 * 1024


def compact(value):
    return json.dumps(value, separators=(",", ":")).encode()


def frame(kind, flags, request, payload=b""):
    return HEADER.pack(b"AUXP", kind, flags, request, len(payload)) + payload


def file_name(name):
    if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,254}", name):
        raise ValueError("invalid fixture file name")
    return name


class Catalog:
    """Pin the advertised files and verify their sizes and digests up front."""

    def __init__(self, root, stack, manifest=None):
        # A different signed manifest for the same files, such as a newer version.
        path = manifest or root / MANIFEST
        if path.is_symlink() or not path.is_file() or path.stat().st_size > MANIFEST_ENVELOPE_LIMIT:
            raise ValueError("expected a bounded regular manifest envelope")
        data = path.read_bytes()
        magic, key, version, size, siglen, tail = data.split(b"\n", 5)
        if (magic != b"AUXINSTALL1" or not re.fullmatch(b"[a-f0-9]{16}", key)
                or not re.fullmatch(b"[1-9][0-9]*", version) or siglen != b"64"
                or not size.isdigit() or not 0 < int(size) <= MANIFEST_LIMIT
                or len(tail) != int(size) + 64):
            raise ValueError("invalid manifest envelope")
        plan = json.loads(tail[:-64].decode())
        self.install_id = plan["install_id"]
        self.manifest = data
        self.files = {}
        self.table = []

        def add(name, role, kind, plain_size, stored_size, digest, path=None):
            file_name(name)
            if name in self.files:
                raise ValueError(f"duplicate provider file {name}")
            path = path or root / name
            if path.is_symlink() or not path.is_file():
                raise ValueError(f"expected regular fixture file {name}")
            stream = stack.enter_context(path.open("rb"))
            if (os.fstat(stream.fileno()).st_size != stored_size
                    or hashlib.file_digest(stream, "sha256").hexdigest() != digest):
                raise ValueError(f"size or hash mismatch for {name}")
            self.files[name] = (stream, stored_size)
            self.table.append(dict(index=len(self.table), name=name, role=role,
                                   kind=kind, size=plain_size, cipher_size=stored_size,
                                   cipher_sha256=digest))

        add(MANIFEST, "manifest", "plain", len(data), len(data), hashlib.sha256(data).hexdigest(), path)
        for item in plan["files"]:
            if item["kind"] not in ("plain", "chunked", "sealed"):
                raise ValueError("unknown manifest file kind")
            add(item["name"], item["role"], item["kind"], item["plain_size"],
                item["cipher_size"], item["cipher_sha256"])


class RequestError(Exception):
    def __init__(self, code, detail):
        super().__init__(detail)
        self.code = code


class ProviderEOF(EOFError):
    """The transport closed between frames."""


class Provider:
    def __init__(self, catalog, before_read=None, tamper=None):
        self.catalog = catalog
        self.before_read = before_read
        self.tamper = tamper
        self.handles = {}
        self.next_handle = 1
        self.limit = FRAME_LIMIT
        self.ready = asyncio.Event()

    async def serve(self, reader, writer):
        try:
            while True:
                # The guest may spend time flushing or verifying without issuing I/O.
                first = await reader.read(1)
                if not first:
                    raise ProviderEOF("provider transport closed")
                async with asyncio.timeout(30):
                    header = first + await reader.readexactly(HEADER.size - 1)
                    magic, kind, flags, request, size = HEADER.unpack(header)
                    if magic != b"AUXP" or flags or size > self.limit:
                        raise ValueError(f"invalid AUXP request header {header.hex()}")
                    body = await reader.readexactly(size)
                    if not self.ready.is_set():
                        if (kind, request, size) != (1, 0, HELLO.size):
                            raise ValueError("expected HELLO")
                        version, reserved, limit, features = HELLO.unpack(body)
                        table = compact({"files": self.catalog.table})
                        self.limit = min(limit, self.limit)
                        if (version < 1 or reserved or limit > 16 * CHUNK
                                or self.limit < max(len(table), 20)):
                            raise ValueError("incompatible provider handshake")
                        writer.write(frame(2, 1, 0, HELLO.pack(1, 0, self.limit, features & 7)))
                        writer.write(frame(3, 0, 0, table))
                        await writer.drain()
                        self.ready.set()
                        continue
                    if not request or kind not in (4, 6, 8, 10):
                        raise ValueError("invalid provider operation or request id")
                    try:
                        if kind == 6 and self.before_read:
                            await self.read_with_disconnect(kind, request, body,
                                                           reader, writer)
                        else:
                            await self.operation(kind, request, body, writer)
                    except (struct.error, UnicodeError):
                        writer.write(frame(0x7fff, 1, request, struct.pack("<I", 1)))
                    except RequestError as exc:
                        writer.write(frame(0x7fff, 1, request,
                                           struct.pack("<I", exc.code) + str(exc).encode()))
                    await writer.drain()
        finally:
            writer.close()
            await writer.wait_closed()

    async def read_with_disconnect(self, kind, request, body, reader, writer):
        operation = asyncio.create_task(
            self.operation(kind, request, body, writer))
        closed = asyncio.create_task(reader.read(1))
        try:
            done, _ = await asyncio.wait((operation, closed),
                                         return_when=asyncio.FIRST_COMPLETED)
            if closed in done:
                data = closed.result()
                if data:
                    raise ValueError("unexpected provider frame during READ")
                raise ProviderEOF("provider transport closed during READ")
            await operation
        finally:
            for task in (operation, closed):
                if not task.done():
                    task.cancel()
            await asyncio.gather(operation, closed, return_exceptions=True)

    async def operation(self, kind, request, body, writer):
        if kind == 4:
            mode, = struct.unpack("<I", body[:4])
            name = body[4:].decode()
            if mode not in (1, 3):
                raise RequestError(10, "read only")
            if name not in self.catalog.files:
                raise RequestError(9, "missing")
            handle = self.next_handle
            self.next_handle += 1
            self.handles[handle] = name
            reply = struct.pack("<QQI", handle, self.catalog.files[name][1], FILE_MODE)
        else:
            fields = struct.unpack("<QQI" if kind == 6 else "<Q", body)
            handle = fields[0]
            if handle not in self.handles:
                raise RequestError(9, "unknown handle")
            name = self.handles[handle]
            stream, size = self.catalog.files[name]
            if kind == 6:
                _, offset, count = fields
                if offset > size or (offset < size and count > size - offset):
                    raise RequestError(11, "read range past EOF")
                if self.before_read:
                    await self.before_read(name, offset, count)
                remaining = 0 if offset == size else count
                stream.seek(offset)
                position = offset
                while True:
                    n = min(self.limit, remaining)
                    data = stream.read(n)
                    if len(data) != n:
                        raise RequestError(7, "short local read")
                    if self.tamper:
                        data = self.tamper(name, position, data)
                    position += n
                    remaining -= n
                    writer.write(frame(7, 3 if remaining else 1, request, data))
                    await writer.drain()
                    if not remaining:
                        return
            elif kind == 8:
                reply = struct.pack("<QII", size, FILE_MODE, 0)
            else:
                del self.handles[handle]
                reply = b""
        writer.write(frame(kind + 1, 1, request, reply))

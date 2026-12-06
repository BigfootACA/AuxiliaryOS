# SPDX-License-Identifier: LGPL-3.0-or-later
"""Edit one uncompressed newc ramdisk without extracting it on the signer."""

import re
import stat


def align4(n):
    return (n + 3) & ~3


def entry(name, mode=0, data=b"", ino=0):
    name = name + b"\0"
    fields = (ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(name), 0)
    header = b"070701" + b"".join(b"%08x" % f for f in fields) + name
    return header.ljust(align4(len(header)), b"\0") + data.ljust(align4(len(data)), b"\0")


def entries(blob):
    offset = 0
    while offset < len(blob):
        hdr = blob[offset:offset + 110]
        if not re.fullmatch(b"070701[0-9a-fA-F]{104}", hdr):
            raise ValueError("invalid newc header")
        fields = [int(hdr[i:i + 8], 16) for i in range(6, 110, 8)]
        size, namesize = fields[6], fields[11]
        end = offset + 110 + namesize
        name = blob[offset + 110:end]
        data = align4(end)
        after = align4(data + size)
        if (not name.endswith(b"\0") or b"\0" in name[:-1] or after > len(blob)):
            raise ValueError("truncated or malformed newc entry")
        name = name[:-1]
        if name == b"TRAILER!!!":
            if size or any(blob[after:]):
                raise ValueError("expected a single newc archive")
            return
        if name.startswith(b"./"):
            name = name[2:]
        if name != b"." and any(p in (b"", b".", b"..") for p in name.split(b"/")):
            raise ValueError("invalid newc path")
        yield name, fields, offset, data, after
        offset = after
    raise ValueError("missing newc trailer")


def personalize(blob, adb_key, report_key, keep_build_keys, validate_adb_keys):
    if len(report_key) != 32:
        raise ValueError("report key must contain exactly 32 raw bytes")
    target = b"etc/adb/adb_keys"
    report = b"etc/auxinstall/report.key"
    private_dir = b"etc/auxinstall"
    parents = (b"etc", b"etc/adb", private_dir)
    existing = b""
    seen = set()
    output = bytearray()
    for name, fields, start, data, after in entries(blob):
        if name in seen:
            raise ValueError("duplicate newc path")
        seen.add(name)
        if name in parents and not stat.S_ISDIR(fields[1]):
            raise ValueError("key parent must be a directory")
        if name == private_dir:
            output.extend(entry(private_dir, stat.S_IFDIR | 0o700))
        elif name in (target, report):
            if not stat.S_ISREG(fields[1]) or fields[4] != 1:
                raise ValueError("key path must be a regular file with one link")
            if name == target and keep_build_keys:
                existing = blob[data:data + fields[6]]
        else:
            output.extend(memoryview(blob)[start:after])
    for parent in parents:
        if parent not in seen:
            output.extend(entry(parent, stat.S_IFDIR | (0o700 if parent == private_dir else 0o755)))
    merged = existing
    if not any(line.split()[:1] == adb_key.split()[:1] for line in existing.splitlines()):
        if merged and not merged.endswith(b"\n"):
            merged += b"\n"
        merged += adb_key
    if validate_adb_keys(merged, "stage2 /etc/adb/adb_keys"):
        raise ValueError("invalid merged adb key list")
    output.extend(entry(target, stat.S_IFREG | 0o644, merged))
    output.extend(entry(report, stat.S_IFREG | 0o400, report_key))
    output.extend(entry(b"TRAILER!!!"))
    return bytes(output)


def ramdisk(record, sealed):
    return b"".join((entry(b"auxinstall", stat.S_IFDIR | 0o700),
                     entry(b"auxinstall/AUXBIND1", stat.S_IFREG | 0o400, record, 1),
                     entry(b"auxinstall/stage2.sealed", stat.S_IFREG | 0o400, sealed, 2),
                     entry(b"TRAILER!!!")))

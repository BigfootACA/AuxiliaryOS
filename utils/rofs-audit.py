#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Focused image regressions. Run on the build host under aux-slot."""

import base64
import hashlib
import os
from pathlib import Path
import re
import select
import shlex
import struct
import subprocess
import sys
import time
import zlib


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def u64(data, offset):
    return struct.unpack_from("<Q", data, offset)[0]


def read(path, offset, size):
    with path.open("rb") as stream:
        stream.seek(offset)
        data = stream.read(size)
    assert len(data) == size
    return bytearray(data)


def write(path, offset, data):
    with path.open("r+b") as stream:
        stream.seek(offset)
        stream.write(data)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def copy(path, name):
    target = output / (name + ".img")
    subprocess.run(["cp", "--reflink=auto", "--sparse=always", path, target], check=True)
    return target


def boot(name, image, checks=None, deadline=180):
    if name in os.environ.get("ROFS_AUDIT_SKIP", "").split(","):
        print(f"{name}: skipped; retain the earlier recorded result", flush=True)
        return
    cmdline = "loglevel=6 usb_gadget_functions=adb "
    cmdline += "rdinit=/bin/sh" if checks is not None else "poweroff_after_test ktest_only=rofs"
    assert re.findall(r"usb_gadget_functions=\S+", cmdline) == ["usb_gadget_functions=adb"]
    args = ["qemu-system-aarch64", "-machine", "virt,virtualization=off", "-accel", accel,
            "-cpu", "host" if accel == "kvm" else "cortex-a72", "-m", "256", "-smp", "1",
            "-display", "none", "-monitor", "none", "-no-reboot", "-nic", "none",
            "-kernel", str(build / "kernel.kern"), "-initrd", str(build / "test-initramfs.cpio"),
            "-drive", f"if=none,file={image},format=raw,id=fixture",
            "-device", "virtio-blk-pci,drive=fixture",
            "-drive", f"if=none,file={dummy},format=raw,id=dummy",
            "-device", "virtio-blk-pci,drive=dummy", "-append", cmdline, "-serial", "stdio"]
    (output / (name + ".command")).write_text(shlex.join(args) + "\n")
    before = digest(image)
    pending = []
    if checks is not None:
        pending = [f"if {check[0] if isinstance(check, tuple) else check}; then echo AUDIT-PASS-{i}; else echo AUDIT-FAIL-{i}; fi"
                   for i, check in enumerate(checks)] + ["poweroff -f"]
        assert all(len(command) < 256 for command in pending), name
    process = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT)
    data = bytearray()
    prompt = bytearray()
    deadline = time.monotonic() + deadline
    try:
        with (output / (name + ".log")).open("wb", buffering=0) as log:
            while time.monotonic() < deadline:
                if select.select([process.stdout], [], [], 1)[0]:
                    chunk = os.read(process.stdout.fileno(), 65536)
                    if not chunk:
                        break
                    log.write(chunk)
                    data.extend(chunk)
                    prompt.extend(chunk)
                    if pending and prompt.endswith(b"# "):
                        process.stdin.write((pending.pop(0) + "\n").encode())
                        process.stdin.flush()
                        prompt.clear()
                if process.poll() is not None:
                    break
            else:
                raise TimeoutError(name)
        status = process.wait(timeout=10)
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=10)
    text = data.decode(errors="replace").replace("\r", "")
    assert status == 0 and before == digest(image), (name, status, "image modified")
    assert f"Command line: {cmdline}" in text, name
    assert not re.search(r"panic|Unhandled|AUDIT-FAIL-\d+\n", text), name
    if checks is None:
        match = re.search(r"rofs: (\d+) passed, 0 failed", text)
        assert match and int(match[1]) >= 62, name
        result = match[0]
    else:
        assert not pending, name
        for i in range(len(checks)):
            assert f"\nAUDIT-PASS-{i}\n" in text, (name, i)
            if isinstance(checks[i], tuple):
                assert checks[i][1] in text, (name, i, checks[i][1])
        result = f"{len(checks)} assertions passed"
    print(f"{name}: QEMU exit={status}, {result}, SHA-256 unchanged", flush=True)


def exfat_entries(path):
    boot = read(path, 0, 512)
    sector, cluster = 1 << boot[108], 1 << (boot[108] + boot[109])
    heap = u32(boot, 88) * sector
    root = heap + (u32(boot, 96) - 2) * cluster
    raw = read(path, root, cluster)
    for pos in range(0, len(raw), 32):
        if raw[pos] == 0x85:
            count = raw[pos + 1]
            entry = raw[pos:pos + (count + 1) * 32]
            name = b"".join(entry[i + 2:i + 32] for i in range(64, len(entry), 32))
            yield name[:entry[35] * 2].decode("utf-16le"), root + pos, entry


def exfat_sum(entry):
    value = 0
    for i, byte in enumerate(entry):
        if i not in (2, 3):
            value = (((value << 15) | (value >> 1)) + byte) & 0xffff
    struct.pack_into("<H", entry, 2, value)


def ntfs_record(path, number):
    boot = read(path, 0, 512)
    cluster = u16(boot, 11) * boot[13]
    size = boot[64]
    size = 1 << (256 - size) if size > 127 else size * cluster
    at = u64(boot, 48) * cluster + number * size
    raw = read(path, at, size)
    assert raw[:4] == b"FILE"
    usa = u16(raw, 4)
    for i in range(1, u16(raw, 6)):
        pos = i * u16(boot, 11) - 2
        raw[pos:pos + 2] = raw[usa + i * 2:usa + i * 2 + 2]
    return at, raw


def ntfs_put(path, at, raw):
    boot = read(path, 0, 512)
    usa = u16(raw, 4)
    for i in range(1, u16(raw, 6)):
        pos = i * u16(boot, 11) - 2
        raw[usa + i * 2:usa + i * 2 + 2] = raw[pos:pos + 2]
        raw[pos:pos + 2] = raw[usa:usa + 2]
    write(path, at, raw)


def ntfs_attrs(raw):
    pos = u16(raw, 20)
    while pos + 8 <= u32(raw, 24) and u32(raw, pos) != 0xffffffff:
        size = u32(raw, pos + 4)
        assert size >= 24
        yield pos, u32(raw, pos)
        pos += size


def ntfs_attr_add(raw, attr):
    size = len(attr)
    pos = next(pos for pos, typ in ntfs_attrs(raw) if typ > 0x20)
    used = u32(raw, 24)
    assert used + size <= len(raw)
    raw[pos + size:used + size] = raw[pos:used]
    raw[pos:pos + size] = attr
    struct.pack_into("<I", raw, 24, used + size)


def ntfs_list_add(raw, data):
    size = (24 + len(data) + 7) & ~7
    attr = bytearray(size)
    struct.pack_into("<II", attr, 0, 0x20, size)
    struct.pack_into("<HH", attr, 12, 0, 15)
    struct.pack_into("<IH", attr, 16, len(data), 24)
    attr[24:24 + len(data)] = data
    ntfs_attr_add(raw, attr)


def ntfs_free_run(path, count):
    boot = read(path, 0, 512)
    cluster = u16(boot, 11) * boot[13]
    run = 0
    for at in range(path.stat().st_size // cluster - 1, 0, -1):
        if any(read(path, at * cluster, cluster)):
            run = 0
        else:
            run += 1
            if run == count:
                return at
    raise AssertionError("no free NTFS run")


def ntfs_run(clusters, lcn=None):
    length = max(1, (clusters.bit_length() + 7) // 8)
    if lcn is None:
        return bytes((length,)) + clusters.to_bytes(length, "little")
    offset = max(1, (lcn.bit_length() + 7) // 8)
    return bytes((length | offset << 4,)) + clusters.to_bytes(length, "little") + lcn.to_bytes(offset, "little")


def ntfs_attr_resize(raw, pos, delta):
    size, used = u32(raw, pos + 4), u32(raw, 24)
    assert delta >= 0 and used + delta <= len(raw)
    raw[pos + size + delta:used + delta] = raw[pos + size:used]
    raw[pos + size:pos + size + delta] = bytes(delta)
    struct.pack_into("<I", raw, pos + 4, size + delta)
    struct.pack_into("<I", raw, 24, used + delta)


def ntfs_index_root(raw, pos, index_size, children):
    data = pos + u16(raw, pos + 20)
    entries = len(children) * 24
    used = 0x20 + entries
    ntfs_attr_resize(raw, pos, used - u32(raw, pos + 16))
    struct.pack_into("<I", raw, pos + 16, used)
    raw[data:data + used] = bytes(used)
    struct.pack_into("<III", raw, data, 0x30, 1, index_size)
    raw[data + 12] = 1
    struct.pack_into("<III", raw, data + 0x10, 0x10, 0x10 + entries, 0x10 + entries)
    for index, child in enumerate(children):
        entry = data + 0x20 + index * 24
        struct.pack_into("<HH", raw, entry + 8, 24, 0)
        struct.pack_into("<H", raw, entry + 12, 3)
        struct.pack_into("<Q", raw, entry + 16, child)


def ntfs_index_node(size, vbn, children):
    block = bytearray(size)
    sectors = size // 512
    block[:4] = b"INDX"
    struct.pack_into("<HH", block, 4, 40, sectors + 1)
    struct.pack_into("<Q", block, 16, vbn)
    entries = bytearray()
    for child in children:
        entry = bytearray(24)
        struct.pack_into("<HH", entry, 8, 24, 0)
        struct.pack_into("<H", entry, 12, 3)
        struct.pack_into("<Q", entry, 16, child)
        entries += entry
    offset = 16 + 2 * (sectors + 1)
    struct.pack_into("<III", block, 24, offset, offset + len(entries), offset + len(entries))
    block[24 + offset:24 + offset + len(entries)] = entries
    struct.pack_into("<H", block, 40, 0x5a5a)
    for index in range(1, sectors + 1):
        end = index * 512 - 2
        struct.pack_into("<H", block, 40 + index * 2, u16(block, end))
        struct.pack_into("<H", block, end, 0x5a5a)
    return block


def ntfs_index_fixture(image, name, roots, leaves):
    index_size, volume = 64 * 1024, 81 * 1024 * 1024
    path = copy(image, name)
    with path.open("r+b") as stream:
        stream.truncate(volume)
    boot_sector = read(path, 0, 512)
    cluster = u16(boot_sector, 11) * boot_sector[13]
    write(path, 40, struct.pack("<Q", volume // u16(boot_sector, 11)))
    at, raw = ntfs_record(path, 5)
    pos = next(pos for pos, typ in ntfs_attrs(raw) if typ == 0x90)
    per = index_size // cluster
    ntfs_index_root(raw, pos, index_size, [slot * per for slot in roots])
    pos = next(pos for pos, typ in ntfs_attrs(raw) if typ == 0xa0)
    struct.pack_into("<QQ", raw, pos + 16, 0, volume // cluster - 1)
    struct.pack_into("<QQQ", raw, pos + 40, volume, volume, volume)
    size, run_offset = u32(raw, pos + 4), u16(raw, pos + 32)
    run = ntfs_run(volume // cluster, 0) + b"\0"
    assert run_offset + len(run) <= size
    raw[pos + run_offset:pos + run_offset + len(run)] = run
    raw[pos + run_offset + len(run):pos + size] = bytes(size - run_offset - len(run))
    ntfs_put(path, at, raw)
    children = [slot * per for slot in leaves]
    for slot in range(roots[0], max(roots[-1], leaves[-1]) + 1):
        block = ntfs_index_node(index_size, slot * per, children if slot == roots[0] else [])
        write(path, slot * index_size, block)
    return path


def checkpoint_edit(path, edit):
    start = u32(read(path, 1024, 3072), 76)
    for cp in (start, start + 512):
        raw = read(path, cp * 4096, 4096)
        last = cp + u32(raw, 136) - 1
        for block in (cp, last):
            data = read(path, block * 4096, 4096)
            edit(data)
            offset = u32(data, 164)
            value = zlib.crc32(data[:offset], 0xf2f52010 ^ 0xffffffff) ^ 0xffffffff
            if offset < 4092:
                value = zlib.crc32(data[offset + 4:], value ^ 0xffffffff) ^ 0xffffffff
            struct.pack_into("<I", data, offset, value)
            write(path, block * 4096, data)


def f2fs_node(path, nid):
    raw = read(path, 1024, 3072)
    cp_start = u32(raw, 76)
    packs = [(cp_start, read(path, cp_start * 4096, 4096)),
             (cp_start + 512, read(path, (cp_start + 512) * 4096, 4096))]
    start, cp = max(packs, key=lambda item: u64(item[1], 0))
    total, flags = u32(cp, 136), u32(cp, 132)
    summary = start + u32(cp, 140) if flags & 4 else start + total - (7 if flags & 0x21 else 4)
    journal = read(path, summary * 4096, 4096)
    off = 0 if flags & 4 else 3584
    for i in range(u16(journal, off)):
        pos = off + 2 + i * 13
        if u32(journal, pos) == nid:
            address = u32(journal, pos + 9)
            return address * 4096, read(path, address * 4096, 4096)
    bitmap = cp[196 if flags & 1024 else 192:]
    if not flags & 1024 and not u32(raw, 1664):
        bitmap = bitmap[u32(cp, 156):]
    index = nid // 455
    block = u32(raw, 84) + 2 * index - (index & 511)
    if bitmap[index // 8] & (0x80 >> (index & 7)):
        block += 512
    nat = read(path, block * 4096, 4096)
    address = u32(nat, nid % 455 * 9 + 5)
    return address * 4096, read(path, address * 4096, 4096)


def f2fs_dentries(path, nid):
    address, inode = f2fs_node(path, nid)
    extra = u16(inode, 360) if inode[3] & 32 else 0
    sb = read(path, 1024, 3072)
    xattr = u16(inode, 362) if u32(sb, 2180) & 64 and extra else 50
    if inode[3] & 4:
        region = (923 - extra // 4 - xattr - 1) * 4
        count = region * 8 // 153
        bitmap = (count + 7) // 8
        names = address + 360 + extra + 4 + region - count * 8
        entries = names - count * 11
        bits = inode[360 + extra + 4:360 + extra + 4 + bitmap]
    else:
        address = u32(inode, 360 + extra) * 4096
        count, bitmap = 214, 27
        bits = read(path, address, bitmap)
        entries = address + 30
        names = entries + count * 11
    index = 0
    while index < count:
        entry = read(path, entries + index * 11, 11)
        length = u16(entry, 8)
        if bits[index // 8] & (1 << (index & 7)) and length:
            yield entries + index * 11, names + index * 8, u32(entry, 4), read(path, names + index * 8, length), entry[:4]
            index += (length + 7) // 8
        else:
            index += 1


def f2fs_inode_refresh(path, nid):
    address, inode = f2fs_node(path, nid)
    sb = read(path, 1024, 3072)
    if not u32(sb, 2180) & 32 or u16(inode, 360) < 12:
        return
    def crc(seed, data):
        return zlib.crc32(data, seed ^ 0xffffffff) ^ 0xffffffff
    value = crc(0xffffffff, sb[108:124])
    value = crc(value, inode[4076:4080])
    value = crc(value, inode[68:72])
    inode[368:372] = bytes(4)
    value = crc(value, inode)
    struct.pack_into("<I", inode, 368, value)
    write(path, address, inode)


def f2fs_sit_journal(path, edit):
    sb = read(path, 1024, 3072)
    start = u32(sb, 76)
    for cp_at in (start, start + 512):
        cp = read(path, cp_at * 4096, 4096)
        flags = u32(cp, 132)
        summary = cp_at + u32(cp, 140) if flags & 4 else cp_at + u32(cp, 136) - (7 if flags & 0x21 else 4)
        block = summary if flags & 4 else summary + 2
        journal = read(path, block * 4096, 4096)
        journal_at = 507 if flags & 4 else 3584
        edit(journal, journal_at)
        write(path, block * 4096, journal)


def f2fs_sit_blocks(path, segment):
    sb = read(path, 1024, 3072)
    sit_blocks = u32(sb, 56) // 2 * 512
    block = u32(sb, 80) + segment // 55
    entry = segment % 55 * 74
    for address in (block, block + sit_blocks):
        data = read(path, address * 4096, 4096)
        blocks = u16(data, entry)
        struct.pack_into("<H", data, entry, (blocks & ~0x3ff) | ((blocks + 1) & 0x3ff))
        write(path, address * 4096, data)


def f2fs_directory_block():
    block = bytearray(4096)
    names = 30 + 214 * 11
    for index in range(214):
        block[index // 8] |= 1 << (index & 7)
        entry = 30 + index * 11
        struct.pack_into("<IH", block, entry + 4, 3, 7)
        block[entry + 10] = 1
        block[names + index * 8:names + index * 8 + 7] = f"{index:07d}".encode()
    return block


def reject(fs):
    return ["mkdir -p /mnt/audit", f"! mount -t {fs} /dev/vdb /mnt/audit",
            f"! mount -t {fs} /dev/vdb /mnt/audit"]


def mounted(fs, *checks):
    return ["mkdir -p /mnt/audit", f"mount -t {fs} /dev/vdb /mnt/audit", *checks,
            "umount /mnt/audit"]


if len(sys.argv) != 4:
    sys.exit("Usage: rofs-audit.py BUILD_DIR REGRESSION_DISK OUTPUT_DIR")
build, disk, output = map(lambda value: Path(value).resolve(), sys.argv[1:])
assert str(output).startswith(str(build) + os.sep)
output.mkdir(parents=True, exist_ok=False)
accel = subprocess.check_output([str(Path(__file__).with_name("qemu-accel.sh"))], text=True).strip()
dummy = output / "dummy.img"
with dummy.open("wb") as stream:
    stream.truncate(1024 * 1024)

boot("normal", disk)
images = {}
for fs, sector in zip(("exfat", "ntfs", "f2fs"), (2048, 133120, 264192)):
    images[fs] = output / (fs + ".img")
    write_data = read(disk, sector * 512, 64 * 1024 * 1024)
    images[fs].write_bytes(write_data)
    del write_data

for valid in (0, 8):
    name = f"exfat-valid-{valid}"
    path = copy(images["exfat"], name)
    for filename, at, entry in exfat_entries(path):
        if filename == "manifest.txt":
            size = u64(entry, 56)
            struct.pack_into("<Q", entry, 40, valid)
            exfat_sum(entry)
            write(path, at, entry)
            expected = b"read-only filesystem fixture\n"[:valid] + bytes(size - valid)
            break
    else:
        raise AssertionError("manifest not found")
    boot(name, path, mounted("exfat", ("base64 /mnt/audit/manifest.txt", "\n" + base64.b64encode(expected).decode() + "\n")))

path = copy(images["exfat"], "exfat-root-cycle")
raw = read(path, 0, 512)
write(path, (u32(raw, 80) << raw[108]) + u32(raw, 96) * 4, struct.pack("<I", u32(raw, 96)))
boot("exfat-root-cycle", path, reject("exfat"))

for kind in ("fixup", "run-bounds", "attribute-list"):
    name = "ntfs-" + kind
    path = copy(images["ntfs"], name)
    at, raw = ntfs_record(path, 5 if kind == "attribute-list" else 0)
    if kind == "fixup":
        struct.pack_into("<H", raw, 6, 2)
        write(path, at, raw)
    else:
        if kind == "attribute-list":
            entry = bytearray(32)
            struct.pack_into("<IH", entry, 0, 0x80, 1)
            ntfs_list_add(raw, entry)
        else:
            pos = next(pos for pos, typ in ntfs_attrs(raw) if typ == 0x80)
            start = pos + u16(raw, pos + 32)
            raw[start:start + 5] = b"\x13\xff\xff\x7f\x01"
        ntfs_put(path, at, raw)
    boot(name, path, reject("ntfs"))

path = copy(images["ntfs"], "ntfs-dirty")
at, raw = ntfs_record(path, 3)
pos = next(pos for pos, typ in ntfs_attrs(raw) if typ == 0x70)
flags = pos + u16(raw, pos + 20) + 10
struct.pack_into("<H", raw, flags, u16(raw, flags) | 1)
ntfs_put(path, at, raw)
boot("ntfs-dirty", path, reject("ntfs") + ["mount -t ntfs -o force /dev/vdb /mnt/audit",
     "test -s /mnt/audit/manifest.txt", "umount /mnt/audit"])
boot("ntfs-raw-unit", images["ntfs"], mounted("ntfs", "cmp /mnt/audit/raw-unit.bin /mnt/audit/compressed/raw-unit.bin"))

path = copy(images["ntfs"], "ntfs-fragmented-unit")
info = subprocess.check_output(["ntfsinfo", "-F", "/compressed/raw-unit.bin", path], text=True)
number = int(re.search(r"Dumping Inode (\d+)", info)[1])
at, raw = ntfs_record(path, number)
pos = next(pos for pos, typ in ntfs_attrs(raw) if typ == 0x80 and not raw[pos + 9])
assert raw[pos + 8] and u16(raw, pos + 12) & 1
start, size = pos + u16(raw, pos + 32), u32(raw, pos + 4)
header = raw[start]
length_bytes, delta_bytes = header & 15, header >> 4
clusters = int.from_bytes(raw[start + 1:start + 1 + length_bytes], "little")
assert clusters > 1 and delta_bytes
end = start + 1 + length_bytes + delta_bytes
first = bytes([header]) + (1).to_bytes(length_bytes, "little") + raw[start + 1 + length_bytes:end]
second = bytes([0x10 | length_bytes]) + (clusters - 1).to_bytes(length_bytes, "little") + b"\x01"
cursor = end
while raw[cursor]:
    cursor += 1 + (raw[cursor] & 15) + (raw[cursor] >> 4)
tail = raw[end:cursor + 1]
replacement = first + second + tail
if len(replacement) > pos + size - start:
    grow = (len(replacement) - (pos + size - start) + 7) & ~7
    used = u32(raw, 24)
    assert used + grow <= len(raw)
    raw[pos + size + grow:used + grow] = raw[pos + size:used]
    size += grow
    struct.pack_into("<I", raw, pos + 4, size)
    struct.pack_into("<I", raw, 24, used + grow)
raw[start:pos + size] = replacement.ljust(pos + size - start, b"\0")
ntfs_put(path, at, raw)
boot("ntfs-fragmented-unit", path, mounted("ntfs", "cmp /mnt/audit/raw-unit.bin /mnt/audit/compressed/raw-unit.bin"))

path = copy(images["ntfs"], "ntfs-segmented-data")
def inode_number(filename):
    info = subprocess.check_output(["ntfsinfo", "-F", filename, path], text=True)
    return int(re.search(r"Dumping Inode (\d+)", info)[1])
number, extension = inode_number("/raw-unit.bin"), inode_number("/symlink")
at, raw = ntfs_record(path, number)
ext_at, ext = ntfs_record(path, extension)
pos = next(pos for pos, typ in ntfs_attrs(raw) if typ == 0x80)
attr = raw[pos:pos + u32(raw, pos + 4)]
start, header = u16(attr, 32), attr[u16(attr, 32)]
length_bytes, delta_bytes = header & 15, header >> 4
clusters = int.from_bytes(attr[start + 1:start + 1 + length_bytes], "little")
lcn = int.from_bytes(attr[start + 1 + length_bytes:start + 1 + length_bytes + delta_bytes], "little", signed=True)
assert clusters > 1 and attr[start + 1 + length_bytes + delta_bytes] == 0
struct.pack_into("<QQ", attr, 16, 1, clusters - 1)
encoded = bytes([header]) + (clusters - 1).to_bytes(length_bytes, "little") + (lcn + 1).to_bytes(delta_bytes, "little", signed=True) + b"\0"
attr[start:] = encoded.ljust(len(attr) - start, b"\0")
ext_start = u16(ext, 20)
ext[ext_start:] = bytes(len(ext) - ext_start)
ext[ext_start:ext_start + len(attr)] = attr
struct.pack_into("<I", ext, ext_start + len(attr), 0xffffffff)
struct.pack_into("<I", ext, 24, ext_start + len(attr) + 8)
struct.pack_into("<Q", ext, 32, number | (u16(raw, 16) << 48))
ntfs_put(path, ext_at, ext)
struct.pack_into("<Q", raw, pos + 24, 0)
raw[pos + start + 1:pos + start + 1 + length_bytes] = (1).to_bytes(length_bytes, "little")
raw[pos + start + 1 + length_bytes + delta_bytes] = 0
entry = bytearray(32)
struct.pack_into("<IH", entry, 0, 0x80, 32)
struct.pack_into("<QQH", entry, 8, 1, extension | (u16(ext, 16) << 48), u16(attr, 14))
ntfs_list_add(raw, entry)
ntfs_put(path, at, raw)
boot("ntfs-segmented-data", path, mounted("ntfs", "cmp /mnt/audit/raw-unit.bin /mnt/audit/compressed/raw-unit.bin"))

path = copy(images["ntfs"], "ntfs-attribute-list-amplification")
at, raw = ntfs_record(path, 5)
entries = bytearray()
for index in range(80):
    entry = bytearray(32)
    struct.pack_into("<IHH", entry, 0, 0x10, 32, 0)
    entry[7] = 0x1a
    struct.pack_into("<QIH", entry, 8, 0, 0, 0)
    entries += entry
boot_sector = read(path, 0, 512)
cluster_size = u16(boot_sector, 11) * boot_sector[13]
clusters = path.stat().st_size // cluster_size
for cluster in range(clusters - 1, 0, -1):
    if cluster_size == 4096 and not any(read(path, cluster * cluster_size, cluster_size)):
        break
else:
    raise AssertionError("no free NTFS cluster")
write(path, cluster * cluster_size, entries)
attr = bytearray(72)
struct.pack_into("<II", attr, 0, 0x20, len(attr))
attr[8] = 1
struct.pack_into("<HH", attr, 12, 0, 15)
struct.pack_into("<QQQ", attr, 16, 0, 0, 0)
struct.pack_into("<H", attr, 32, 64)
struct.pack_into("<QQQ", attr, 40, 4096, len(entries), len(entries))
attr[64:69] = bytes((0x21, 1, cluster & 0xff, (cluster >> 8) & 0xff, 0))
ntfs_attr_add(raw, attr)
ntfs_put(path, at, raw)
boot("ntfs-attribute-list-amplification", path,
     reject("ntfs") + [("echo audit-alive", "\naudit-alive\n")], deadline=60)

path = copy(images["ntfs"], "ntfs-attribute-list-large")
at, raw = ntfs_record(path, 5)
entries = bytearray()
for index in range(300):
    entry = bytearray(32)
    struct.pack_into("<IHH", entry, 0, 0x10, 32, 0)
    entry[7] = 0x1a
    entries += entry
free = ntfs_free_run(path, 3)
write(path, free * 4096, entries)
attr = bytearray(80)
struct.pack_into("<II", attr, 0, 0x20, len(attr))
attr[8] = 1
struct.pack_into("<HH", attr, 12, 0, 15)
struct.pack_into("<QQQ", attr, 40, 64 * 1024 * 1024, 64 * 1024 * 1024, 64 * 1024 * 1024)
struct.pack_into("<QQ", attr, 16, 0, 64 * 1024 * 1024 // 4096 - 1)
struct.pack_into("<H", attr, 32, 64)
run = ntfs_run(3, free) + ntfs_run(64 * 1024 * 1024 // 4096 - 3) + b"\0"
attr[64:64 + len(run)] = run
ntfs_attr_add(raw, attr)
ntfs_put(path, at, raw)
boot("ntfs-attribute-list-large", path,
     reject("ntfs") + [("echo audit-alive", "\naudit-alive\n")], deadline=60)

path = copy(images["ntfs"], "ntfs-attribute-list-external")
at, raw = ntfs_record(path, 5)
entries = bytearray()
for index in range(65):
    entry = bytearray(40)
    struct.pack_into("<IHH", entry, 0, 0x90, 40, 0)
    entry[6] = 4
    entry[7] = 32
    struct.pack_into("<Q", entry, 16, 6)
    entry[32:40] = "$I30".encode("utf-16le")
    entries += entry
free = ntfs_free_run(path, 1)
write(path, free * 4096, entries)
attr = bytearray(80)
struct.pack_into("<II", attr, 0, 0x20, len(attr))
attr[8] = 1
struct.pack_into("<HH", attr, 12, 0, 15)
struct.pack_into("<QQQ", attr, 40, 4096, len(entries), len(entries))
struct.pack_into("<H", attr, 32, 64)
run = ntfs_run(1, free) + b"\0"
attr[64:64 + len(run)] = run
ntfs_attr_add(raw, attr)
ntfs_put(path, at, raw)
boot("ntfs-attribute-list-external", path,
     reject("ntfs") + [("echo audit-alive", "\naudit-alive\n")], deadline=60)

path = copy(images["ntfs"], "ntfs-index-vbn-overflow")
at, raw = ntfs_record(path, 5)
pos = next(pos for pos, typ in ntfs_attrs(raw) if typ == 0x90)
data = pos + u16(raw, pos + 20)
header = data + 0x10
entry = header + u32(raw, header)
size = u16(raw, entry + 8)
assert size >= 24 and u16(raw, entry + 12) & 1
struct.pack_into("<Q", raw, entry + size - 8, 0x2000000000000000)
ntfs_put(path, at, raw)
boot("ntfs-index-vbn-overflow", path,
     reject("ntfs") + [("echo audit-alive", "\naudit-alive\n")], deadline=60)

path = copy(images["ntfs"], "ntfs-index-vbn-header")
raw = read(path, 0, path.stat().st_size)
candidates = [at for at in range(0, len(raw) - 4, 4096) if raw[at:at + 4] == b"INDX"]
assert candidates, "no INDX allocation block"
write(path, candidates[0] + 16, struct.pack("<Q", 1))
del raw
boot("ntfs-index-vbn-header", path,
     reject("ntfs") + [("echo audit-alive", "\naudit-alive\n")], deadline=60)

path = ntfs_index_fixture(images["ntfs"], "ntfs-index-budget-ok", [256], range(257, 1280))
boot("ntfs-index-budget-ok", path, mounted("ntfs", "test -d /mnt/audit"), deadline=60)

path = ntfs_index_fixture(images["ntfs"], "ntfs-index-budget", [256, 1280], range(257, 1280))
boot("ntfs-index-budget", path,
     reject("ntfs") + [("echo audit-alive", "\naudit-alive\n")], deadline=60)

path = copy(images["ntfs"], "ntfs-junction")
info = subprocess.check_output(["ntfsinfo", "-F", "/manifest.txt", path], text=True)
number = int(re.search(r"Dumping Inode (\d+)", info)[1])
at, raw = ntfs_record(path, number)
pos = next(pos for pos, typ in ntfs_attrs(raw) if typ == 0x80)
assert raw[pos + 8] == 0
data = pos + u16(raw, pos + 20)
target = "\\??\\C:\\m".encode("utf-16le")
assert u32(raw, pos + 4) >= 24 + 16 + len(target)
struct.pack_into("<I", raw, pos, 0xc0)
struct.pack_into("<I", raw, pos + 16, 8 + 8 + len(target))
struct.pack_into("<IHH", raw, data, 0xa0000003, 8 + len(target), 0)
struct.pack_into("<HHHH", raw, data + 8, 0, len(target), 0, len(target))
raw[data + 16:data + 16 + len(target)] = target
ntfs_put(path, at, raw)
boot("ntfs-junction", path,
     mounted("ntfs", "test \"$(readlink /mnt/audit/manifest.txt)\" = m"), deadline=60)

for kind in ("payload", "bitmap", "summary"):
    name = "f2fs-cp-" + kind
    path = copy(images["f2fs"], name)
    if kind == "payload":
        checkpoint_edit(path, lambda raw: struct.pack_into("<I", raw, 136, 3))
    elif kind == "bitmap":
        checkpoint_edit(path, lambda raw: struct.pack_into("<II", raw, 156, 0xffffff00, 0x100))
    else:
        checkpoint_edit(path, lambda raw: struct.pack_into("<I", raw, 140, 0))
    boot(name, path, reject("f2fs"))

path = copy(images["f2fs"], "f2fs-fallback")
raw = read(path, 1024, 3072)
start = u32(raw, 76)
newest = max((start, start + 512), key=lambda block: u64(read(path, block * 4096, 8), 0))
write(path, newest * 4096, bytes(4096))
boot("f2fs-fallback", path, mounted("f2fs", "test -d /mnt/audit/deep"))

path = copy(images["f2fs"], "f2fs-node-owner")
at, raw = f2fs_node(path, u32(read(path, 1024, 3072), 96))
struct.pack_into("<I", raw, 4076, 1)
write(path, at, raw)
boot("f2fs-node-owner", path, reject("f2fs"))

path = copy(images["f2fs"], "f2fs-nokey-name")
root = u32(read(path, 1024, 3072), 96)
encrypted = next(nid for _, _, nid, name, _ in f2fs_dentries(path, root) if name == b"encrypted")
entry, name_at, nid, ciphertext, name_hash = next(item for item in f2fs_dentries(path, encrypted) if item[3] not in (b".", b".."))
ciphertext[:2] = b"\0/"
write(path, name_at, ciphertext)
f2fs_inode_refresh(path, encrypted)
encoded = base64.urlsafe_b64encode(name_hash + bytes(4) + ciphertext).decode().rstrip("=")
boot("f2fs-nokey-name", path, mounted("f2fs", ("ls /mnt/audit/encrypted", "\n" + encoded + "\n"),
     (f"! cat /mnt/audit/encrypted/{encoded} >/dev/null", ": Required key not available\n")))

path = copy(images["f2fs"], "f2fs-nokey-long")
entry, name_at, nid, _, name_hash = next(item for item in f2fs_dentries(path, encrypted) if item[3] not in (b".", b".."))
address, inode = f2fs_node(path, encrypted)
extra = u16(inode, 360) if inode[3] & 32 else 0
if inode[3] & 4:
    bitmap_at = address + 360 + extra + 4
    xattr = u16(inode, 362) if u32(read(path, 1024, 3072), 2180) & 64 and extra else 50
    region = (923 - extra // 4 - xattr - 1) * 4
    count = region * 8 // 153
    entries = bitmap_at + region - count * 19
else:
    bitmap_at = u32(inode, 360 + extra) * 4096
    entries = bitmap_at + 30
index = (entry - entries) // 11
ciphertext = bytes((i * 37) % 256 for i in range(160))
write(path, name_at, ciphertext)
write(path, entry + 8, struct.pack("<H", len(ciphertext)))
bits = read(path, bitmap_at, 27)
for slot in range(index, index + 20):
    bits[slot // 8] |= 1 << (slot & 7)
write(path, bitmap_at, bits)
f2fs_inode_refresh(path, encrypted)
encoded = base64.urlsafe_b64encode(name_hash + bytes(4) + ciphertext[:149] + hashlib.sha256(ciphertext[149:]).digest()).decode().rstrip("=")
boot("f2fs-nokey-long", path, mounted("f2fs", ("ls /mnt/audit/encrypted", "\n" + encoded + "\n"),
     f"audit_head={encoded[:126]}", f"audit_tail={encoded[126:]}",
     ("! cat /mnt/audit/encrypted/$audit_head$audit_tail >/dev/null", ": Required key not available\n")))

if "f2fs-large" not in os.environ.get("ROFS_AUDIT_SKIP", "").split(","):
    path = output / "f2fs-large.img"
    with path.open("wb") as stream:
        stream.truncate(2 * 1024**3)
    with (output / "large-mkfs.log").open("w") as log:
        subprocess.run(["mkfs.f2fs", "-q", "-f", path], stdout=log, stderr=subprocess.STDOUT, check=True)
    with (output / "large-fsck.log").open("w") as log:
        subprocess.run(["fsck.f2fs", "--dry-run", "-f", path], stdout=log, stderr=subprocess.STDOUT, check=True)
    boot("f2fs-large", path, mounted("f2fs", "test -d /mnt/audit"))

path = copy(images["f2fs"], "f2fs-directory-amplification")
sb = read(path, 1024, 3072)
root = u32(sb, 96)
address, inode = f2fs_node(path, root)
extra = u16(inode, 360) if inode[3] & 32 else 0
xattr = u16(inode, 362) if u32(sb, 2180) & 64 and extra else 50
direct = 923 - extra // 4 - xattr
first = 360 + extra
block = u32(inode, first)
assert not inode[3] & 4 and block and direct >= 400
write(path, block * 4096, f2fs_directory_block())
struct.pack_into("<Q", inode, 16, 64 * 1024 * 1024)
for index in range(400):
    struct.pack_into("<I", inode, first + index * 4, block)
write(path, address, inode)
f2fs_inode_refresh(path, root)
boot("f2fs-directory-amplification", path,
     reject("f2fs") + [("echo audit-alive", "\naudit-alive\n")], deadline=60)

path = copy(images["f2fs"], "f2fs-sit-journal")
def bad_vblocks(data, at):
    for index in range(u16(data, at)):
        pos = at + 2 + index * 78
        blocks = u16(data, pos + 4)
        struct.pack_into("<H", data, pos + 4, (blocks & ~0x3ff) | 513)
f2fs_sit_journal(path, bad_vblocks)
boot("f2fs-sit-journal", path,
     reject("f2fs") + [("echo audit-alive", "\naudit-alive\n")], deadline=60)

path = copy(images["f2fs"], "f2fs-sit-block")
sb = read(path, 1024, 3072)
address, _ = f2fs_node(path, u32(sb, 96))
segment = (address // 4096 - u32(sb, 92)) // 512
def drop_segment(data, at):
    count = u16(data, at)
    end = at + 2 + count * 78
    for index in range(count):
        pos = at + 2 + index * 78
        if u32(data, pos) == segment:
            data[pos:end - 78] = data[pos + 78:end]
            data[end - 78:end] = bytes(78)
            struct.pack_into("<H", data, at, count - 1)
            return
    raise AssertionError("root segment missing from SIT journal")
f2fs_sit_journal(path, drop_segment)
f2fs_sit_blocks(path, segment)
boot("f2fs-sit-block", path,
     reject("f2fs") + [("echo audit-alive", "\naudit-alive\n")], deadline=60)
print("Selected image regressions passed; retain earlier logs for explicitly skipped cases.")

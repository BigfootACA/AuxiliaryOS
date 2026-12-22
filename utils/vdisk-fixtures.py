#!/usr/bin/env python3
"""Generate vdisk test fixtures with host qemu-img at test time."""

import hashlib
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

QCOW_MAGIC = 0x514649FB
QCOW_OFLAG_COPIED = 1 << 63
QCOW_OFLAG_COMPRESSED = 1 << 62
QCOW_OFLAG_ZERO = 1
L1E_OFFSET_MASK = 0x00FFFFFFFFFFFE00
L2E_OFFSET_MASK = 0x00FFFFFFFFFFFE00
REFT_OFFSET_MASK = 0xFFFFFFFFFFFFFE00
BACKING_FORMAT_MAGIC = 0xE2792ACA
EMPTY_ZSTD_FRAME = bytes.fromhex("28b52ffd240001000099e9d851")


def zstd_one_byte_frame(value):
    return bytes.fromhex("28b52ffd2001090000") + bytes([value & 0xFF])


def zstd_rle_frame(size, value=0):
    if size < 256 or size > 128 * 1024:
        raise ValueError("unsupported RLE frame size")
    header = b"\x28\xb5\x2f\xfd\x60" + struct.pack("<H", size - 256)
    block_header = (size << 3) | (1 << 1) | 1
    return header + block_header.to_bytes(3, "little") + bytes([value & 0xFF])


def run(args):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.PIPE)


def pattern(size, seed):
    state = seed & 0xFFFFFFFF
    out = bytearray(size)
    for i in range(size):
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= state >> 17
        state ^= (state << 5) & 0xFFFFFFFF
        out[i] = state & 0xFF
    return bytes(out)


def compressible(size):
    block = bytes(((i * 31 + 7) & 0xFF) for i in range(4096))
    return (block * ((size + len(block) - 1) // len(block)))[:size]


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def u32be(data, off):
    return struct.unpack_from(">I", data, off)[0]


def u64be(data, off):
    return struct.unpack_from(">Q", data, off)[0]


def set_u32be(data, off, value):
    struct.pack_into(">I", data, off, value & 0xFFFFFFFF)


def set_u16be(data, off, value):
    struct.pack_into(">H", data, off, value & 0xFFFF)


def set_u64be(data, off, value):
    struct.pack_into(">Q", data, off, value & 0xFFFFFFFFFFFFFFFF)


def parse_layout(data):
    if len(data) < 112:
        raise SystemExit("fixture image too small to parse")
    info = {
        "version": u32be(data, 4),
        "backing_offset": u64be(data, 8),
        "backing_size": u32be(data, 16),
        "cluster_bits": u32be(data, 20),
        "size": u64be(data, 24),
        "l1_size": u32be(data, 36),
        "l1_offset": u64be(data, 40),
        "reftable_offset": u64be(data, 48),
        "reftable_clusters": u32be(data, 56),
        "nb_snapshots": u32be(data, 60),
        "snapshots_offset": u64be(data, 64),
        "incompatible": u64be(data, 72),
        "refcount_order": u32be(data, 96),
        "header_length": u32be(data, 100),
        "compression_type": data[104],
        "l1": [],
        "l2_tables": {},
        "reftable": [],
        "compressed": [],
    }
    cs = 1 << info["cluster_bits"]
    info["cluster_size"] = cs
    l1_size = info["l1_size"]
    if l1_size and info["l1_offset"] + l1_size * 8 <= len(data):
        for i in range(l1_size):
            entry = u64be(data, info["l1_offset"] + i * 8)
            info["l1"].append(entry)
            l2off = entry & L1E_OFFSET_MASK
            if not l2off or l2off + cs > len(data):
                continue
            l2 = [u64be(data, l2off + j * 8) for j in range(cs // 8)]
            info["l2_tables"][l2off] = l2
            shift = 62 - (info["cluster_bits"] - 8)
            mask = (1 << (info["cluster_bits"] - 8)) - 1
            for idx, l2entry in enumerate(l2):
                if l2entry & QCOW_OFLAG_COMPRESSED:
                    coffset = l2entry & ((1 << shift) - 1)
                    nb_csectors = ((l2entry >> shift) & mask) + 1
                    csize = nb_csectors * 512 - (coffset & 511)
                    info["compressed"].append({
                        "l2off": l2off, "index": idx, "entry": l2entry,
                        "coffset": coffset, "csize": csize,
                    })
    rt_bytes = info["reftable_clusters"] * cs
    if rt_bytes and info["reftable_offset"] + rt_bytes <= len(data):
        for i in range(rt_bytes // 8):
            info["reftable"].append(
                u64be(data, info["reftable_offset"] + i * 8))
    return info


def expected_raw(image, expected_dir):
    raw = expected_dir / (image.name + ".raw")
    run(["qemu-img", "convert", "-f", "qcow2", "-O", "raw",
         str(image), str(raw)])
    data = raw.read_bytes()
    raw.unlink()
    return len(data), sha256_bytes(data)


def count_compressed(data):
    return len(parse_layout(data)["compressed"])


def patch_compressed_entry(data, layout, comp, nb_sectors):
    shift = 62 - (layout["cluster_bits"] - 8)
    off_mask = (1 << shift) - 1
    l2off = comp["l2off"] + comp["index"] * 8
    coffset = u64be(data, l2off) & off_mask
    entry = coffset | ((nb_sectors - 1) << shift) | QCOW_OFLAG_COMPRESSED
    set_u64be(data, l2off, entry)
    return coffset


def last_compressed_stream(data):
    comps = parse_layout(data)["compressed"]
    if not comps:
        raise SystemExit("fixture has no compressed cluster")
    comp = max(comps, key=lambda c: c["coffset"])
    inflate = zlib.decompressobj(-12)
    inflate.decompress(data[comp["coffset"]:comp["coffset"] + comp["csize"]])
    if not inflate.eof:
        raise SystemExit("compressed stream does not end inside its sectors")
    used = comp["csize"] - len(inflate.unused_data)
    return comp["coffset"], used, comp["csize"]


def extend_compressed_range(data, coffset, csize):
    end = coffset + csize
    if len(data) < end:
        data.extend(b"\0" * (end - len(data)))


def build_memory_budget_fixture():
    cluster_bits = 9
    cs = 1 << cluster_bits
    l1_entries = 1 << 20
    refcount_blocks = 65
    refcount_table_clusters = 2
    refcount_table_cluster = 1
    refcount_block_cluster = refcount_table_cluster + refcount_table_clusters
    l1_cluster = refcount_block_cluster + refcount_blocks
    l1_offset = l1_cluster * cs
    total_size = 32 * 1024 * 1024
    if l1_offset + l1_entries * 8 > total_size:
        raise SystemExit("memory budget fixture layout overflow")
    virtual_size = l1_entries * (1 << ((cluster_bits - 3) + cluster_bits))
    data = bytearray(total_size)
    set_u32be(data, 0, QCOW_MAGIC)
    set_u32be(data, 4, 3)
    set_u32be(data, 20, cluster_bits)
    set_u64be(data, 24, virtual_size)
    set_u32be(data, 36, l1_entries)
    set_u64be(data, 40, l1_offset)
    set_u64be(data, 48, refcount_table_cluster * cs)
    set_u32be(data, 56, refcount_table_clusters)
    set_u64be(data, 64, 0)
    set_u32be(data, 96, 4)
    set_u32be(data, 100, 104)
    for index in range(refcount_blocks):
        block_cluster = refcount_block_cluster + index
        set_u64be(data, refcount_table_cluster * cs + index * 8,
                  block_cluster * cs)
        start = block_cluster * cs
        data[start:start + cs] = b"\x00\x01" * (cs // 2)
    return data


def build_refcount_budget_fixture():
    cluster_bits = 9
    cs = 1 << cluster_bits
    refcount_order = 6
    refcount_block_bits = cluster_bits - (refcount_order - 3)
    l2_data_entries = 40
    refcount_blocks = 44
    refcount_table_clusters = 1
    refcount_table_cluster = 1
    refcount_block_cluster = refcount_table_cluster + refcount_table_clusters
    refcount_block_count = refcount_blocks
    l1_cluster = refcount_block_cluster + refcount_block_count
    l1_offset = l1_cluster * cs
    l2_cluster = l1_cluster + 1
    data_start_cluster = 256
    last_data_cluster = data_start_cluster + (l2_data_entries - 1) * 64
    total_clusters = last_data_cluster + 1
    virtual_size = (cs // 8) * cs
    data = bytearray(total_clusters * cs)
    set_u32be(data, 0, QCOW_MAGIC)
    set_u32be(data, 4, 3)
    set_u32be(data, 20, cluster_bits)
    set_u64be(data, 24, virtual_size)
    set_u32be(data, 36, 1)
    set_u64be(data, 40, l1_offset)
    set_u64be(data, 48, refcount_table_cluster * cs)
    set_u32be(data, 56, refcount_table_clusters)
    set_u64be(data, 64, 0)
    set_u32be(data, 96, refcount_order)
    set_u32be(data, 100, 104)
    for block_index in range(refcount_block_count):
        set_u64be(data, refcount_table_cluster * cs + block_index * 8,
                  (refcount_block_cluster + block_index) * cs)
        start = (refcount_block_cluster + block_index) * cs
        data[start:start + cs] = b"\x00\x00\x00\x00\x00\x00\x00\x01" * (cs // 8)
    set_u64be(data, l1_offset, l2_cluster * cs)
    for index in range(l2_data_entries):
        data_cluster = data_start_cluster + index * 64
        set_u64be(data, l2_cluster * cs + index * 8, data_cluster * cs)
        data[data_cluster * cs:(data_cluster + 1) * cs] = pattern(
            cs, 0x51A00000 + index)
    return data


def build_ranges_overflow():
    cluster_bits = 9
    cs = 1 << cluster_bits
    l1_entries = 4097
    l2_entries = cs // 8
    virtual_size = l1_entries * l2_entries * cs
    l1_clusters = (l1_entries * 8 + cs - 1) // cs
    l1_offset = 4 * cs
    l2_start_cluster = 4 + l1_clusters
    total_clusters = l2_start_cluster + l1_entries
    if total_clusters > 2 * (cs * 8):
        raise SystemExit("ranges overflow fixture needs more refcount blocks")
    data = bytearray(total_clusters * cs)
    set_u32be(data, 0, QCOW_MAGIC)
    set_u32be(data, 4, 3)
    set_u64be(data, 8, 0)
    set_u32be(data, 16, 0)
    set_u32be(data, 20, cluster_bits)
    set_u64be(data, 24, virtual_size)
    set_u32be(data, 32, 0)
    set_u32be(data, 36, l1_entries)
    set_u64be(data, 40, l1_offset)
    set_u64be(data, 48, cs)
    set_u32be(data, 56, 1)
    set_u32be(data, 60, 0)
    set_u64be(data, 64, 0)
    set_u64be(data, 72, 0)
    set_u64be(data, 80, 0)
    set_u64be(data, 88, 0)
    set_u32be(data, 96, 0)
    set_u32be(data, 100, 104)
    set_u64be(data, cs, 2 * cs)
    set_u64be(data, cs + 8, 3 * cs)
    data[2 * cs:4 * cs] = b"\xff" * (2 * cs)
    for i in range(l1_entries):
        set_u64be(data, l1_offset + i * 8,
                  QCOW_OFLAG_COPIED | ((l2_start_cluster + i) * cs))
    return bytes(data)


def build_ranges_scaled_fixture():
    cluster_bits = 12
    cs = 1 << cluster_bits
    l1_entries = 4097
    l2_entries = cs // 8
    virtual_size = l1_entries * l2_entries * cs
    l1_bytes = l1_entries * 8
    l1_clusters = (l1_bytes + cs - 1) // cs
    refcount_block_bits = cluster_bits - (4 - 3)
    refcount_block_size = 1 << refcount_block_bits
    l1_cluster = 5
    l1_offset = l1_cluster * cs
    l2_start_cluster = l1_cluster + l1_clusters
    total_clusters = l2_start_cluster + l1_entries
    refcount_blocks = (total_clusters + refcount_block_size - 1) // refcount_block_size
    data = bytearray(total_clusters * cs)
    set_u32be(data, 0, QCOW_MAGIC)
    set_u32be(data, 4, 3)
    set_u32be(data, 20, cluster_bits)
    set_u64be(data, 24, virtual_size)
    set_u32be(data, 36, l1_entries)
    set_u64be(data, 40, l1_offset)
    set_u64be(data, 48, cs)
    set_u32be(data, 56, 1)
    set_u64be(data, 64, 0)
    set_u32be(data, 96, 4)
    set_u32be(data, 100, 104)
    for index in range(refcount_blocks):
        block_cluster = 2 + index
        set_u64be(data, cs + index * 8, block_cluster * cs)
        start = block_cluster * cs
        data[start:start + cs] = b"\x00\x01" * (cs // 2)
    for index in range(l1_entries):
        set_u64be(data, l1_offset + index * 8,
                  (l2_start_cluster + index) * cs)
    return bytes(data)


def patch_backing(path, backing, backing_fmt=None):
    data = bytearray(Path(path).read_bytes())
    cs = 1 << u32be(data, 20)
    header_length = 72 if u32be(data, 4) == 2 else u32be(data, 100)
    if cs < 1024 or header_length >= cs - 512:
        raise SystemExit(f"{path}: cluster too small for backing patch")
    backing_bytes = backing.encode()
    if b"\0" in backing_bytes or len(backing_bytes) >= 1024:
        raise SystemExit(f"{path}: invalid backing string")
    region_end = cs - 512
    data[header_length:region_end] = b"\0" * (region_end - header_length)
    pos = header_length
    if backing_fmt:
        fmt_bytes = backing_fmt.encode()
        data[pos:pos + 8] = struct.pack(">II", BACKING_FORMAT_MAGIC,
                                        len(fmt_bytes))
        pos += 8
        data[pos:pos + len(fmt_bytes)] = fmt_bytes
        pos += (len(fmt_bytes) + 7) & ~7
    data[pos:pos + 8] = struct.pack(">II", 0, 0)
    data[region_end:region_end + len(backing_bytes)] = backing_bytes
    set_u64be(data, 8, region_end)
    set_u32be(data, 16, len(backing_bytes))
    Path(path).write_bytes(data)


def first_data_cluster(layout):
    cs = layout["cluster_size"]
    for l2 in layout["l2_tables"].values():
        for entry in l2:
            if entry & QCOW_OFLAG_COMPRESSED:
                continue
            off = entry & L2E_OFFSET_MASK
            if off:
                return off // cs
    raise SystemExit("fixture has no allocated data cluster")


def replace_backing_base(src, dst, backing, backing_fmt=None):
    shutil.copyfile(src, dst)
    patch_backing(dst, backing, backing_fmt)


def create_raw_fixtures(qemu_img, qemu_io, out, tmp, manifest):
    good = out / "good"
    good.mkdir()
    chain = good / "chain"
    chain.mkdir()

    raw256 = pattern(256 * 1024, 0x13572468)
    raw_comp = compressible(256 * 1024)
    base_raw = (pattern(65536, 0x11111111) + bytes(65536) +
                pattern(65536, 0x22222222) + pattern(65536, 0x33333333))
    raw_path = tmp / "data.raw"

    def convert(raw, name, options=None, compress=False):
        raw_path.write_bytes(raw)
        target = good / name
        args = ["qemu-img", "convert", "-f", "raw", "-O", "qcow2"]
        if compress:
            args.append("-c")
        if options:
            args += ["-o", options]
        run(args + [str(raw_path), str(target)])
        return target

    v2 = convert(raw256, "v2.qcow2", "compat=0.10")
    v3 = convert(raw256, "v3.qcow2", "compat=1.1")
    zlib_img = convert(raw_comp, "zlib.qcow2",
                       "compat=1.1,compression_type=zlib", compress=True)
    zstd_img = convert(raw_comp, "zstd.qcow2",
                       "compat=1.1,compression_type=zstd", compress=True)
    if count_compressed(zlib_img.read_bytes()) == 0:
        raise SystemExit("zlib fixture has no compressed cluster")
    if count_compressed(zstd_img.read_bytes()) == 0:
        raise SystemExit("zstd fixture has no compressed cluster")
    zlib_layout = parse_layout(zlib_img.read_bytes())
    first_zlib = next((c for c in zlib_layout["compressed"]
                       if c["index"] == 0), None)
    if not first_zlib:
        raise SystemExit("zlib fixture has no sector-0 compressed cluster")
    refcount2 = convert(pattern(256 * 1024, 0x22222222), "refcount2.qcow2",
                        "compat=1.1,cluster_size=4096,refcount_bits=2")
    refcount4 = convert(pattern(256 * 1024, 0x44444444), "refcount4.qcow2",
                        "compat=1.1,cluster_size=4096,refcount_bits=4")
    refcount_budget = good / "refcount-budget.qcow2"
    refcount_budget.write_bytes(build_refcount_budget_fixture())
    csize_plus = convert(compressible(4096), "csize-plus.qcow2",
                         "compat=1.1,cluster_size=4096", compress=True)
    csize_data = bytearray(csize_plus.read_bytes())
    csize_layout = parse_layout(csize_data)
    csize_comp = next((c for c in csize_layout["compressed"]
                       if c["index"] == 0), None)
    if not csize_comp:
        raise SystemExit("csize-plus fixture has no compressed cluster")
    csize_low = csize_comp["coffset"] & 511
    csize_sectors = (csize_layout["cluster_size"] // 512) + 1
    csize_patched = csize_sectors * 512 - csize_low
    if csize_patched != csize_layout["cluster_size"] + 512:
        raise SystemExit("csize-plus extent is not the largest allowed")
    csize_offset = patch_compressed_entry(csize_data, csize_layout,
                                          csize_comp, csize_sectors)
    extend_compressed_range(csize_data, csize_offset, csize_patched)
    csize_data[csize_offset + csize_comp["csize"]:
               csize_offset + csize_patched] = (
        b"\0" * (csize_patched - csize_comp["csize"]))
    csize_plus.write_bytes(csize_data)

    # the file ends with the last stream, inside the sectors its entry counts
    csize_eof = convert(compressible(16384), "csize-eof.qcow2",
                        "compat=1.1,cluster_size=4096", compress=True)
    eof_data = csize_eof.read_bytes()
    coffset, used, csize = last_compressed_stream(eof_data)
    if used >= csize:
        raise SystemExit("csize-eof fixture has no sector padding to cut")
    csize_eof.write_bytes(eof_data[:coffset + used])

    sparse = good / "sparse.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(sparse), "256K"])
    run(["qemu-io", "-f", "qcow2", "-c", "write -P 0x77 131072 65536",
         str(sparse)])

    snapshot = convert(compressible(64 * 1024), "snapshot.qcow2",
                       "compat=1.1,cluster_size=4096")
    run(["qemu-img", "snapshot", "-c", "snap1", str(snapshot)])
    run(["qemu-io", "-f", "qcow2", "-c", "write -P 0x42 0 4096",
         str(snapshot)])
    run(["qemu-img", "snapshot", "-c", "snap2", str(snapshot)])

    base = convert(base_raw, "base.qcow2", "compat=1.1")
    child = good / "child.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         "-b", "base.qcow2", "-F", "qcow2", str(child), "256K"])
    run(["qemu-io", "-f", "qcow2", "-c", "write -P 0x5a 0 65536",
         "-c", "write -P 0xa5 196608 16384", str(child)])
    grandchild = good / "grandchild.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         "-b", "child.qcow2", "-F", "qcow2", str(grandchild), "256K"])
    run(["qemu-io", "-f", "qcow2", "-c", "write -P 0x33 131072 8192",
         str(grandchild)])
    child_larger = good / "child-larger.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         "-b", "base.qcow2", "-F", "qcow2", str(child_larger), "512K"])
    run(["qemu-io", "-f", "qcow2", "-c", "write -P 0x6c 0 65536",
         "-c", "write -P 0xc6 262144 65536", str(child_larger)])

    raw_base = good / "raw-base"
    raw_base.write_bytes(pattern(128 * 1024, 0x44444444))
    raw_child = good / "raw-child.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         "-b", "raw-base", "-F", "raw", str(raw_child), "256K"])
    run(["qemu-io", "-f", "qcow2", "-c", "write -P 0x9a 65536 16384",
         str(raw_child)])

    os.symlink("base.qcow2", good / "alias-link.qcow2")
    alias = good / "alias-child.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(alias), "256K"])
    patch_backing(alias, "alias-link.qcow2", "qcow2")

    raw_mbr = bytearray(2 * 1024 * 1024)
    struct.pack_into("<B3xB3xII", raw_mbr, 446,
                     0, 0x83, 2048, 2048)
    raw_mbr[510:512] = b"\x55\xaa"
    part = convert(bytes(raw_mbr), "part.qcow2",
                   "compat=1.1,cluster_size=4096")

    prev = chain / "c00.qcow2"
    run(["qemu-img", "create", "-f", "qcow2",
         "-o", "compat=1.1,cluster_size=4096", str(prev), "64K"])
    for i in range(1, 17):
        cur = chain / f"c{i:02d}.qcow2"
        run(["qemu-img", "create", "-f", "qcow2",
             "-o", "compat=1.1,cluster_size=4096",
             "-b", prev.name, "-F", "qcow2", str(cur), "64K"])
        prev = cur
    c15 = chain / "c15.qcow2"

    images = [
        (v2, "auto", 0, 0),
        (v3, "auto", 0, 0),
        (sparse, "auto", 0, 0),
        (zlib_img, "auto", 0, 0),
        (zstd_img, "auto", 0, 0),
        (refcount2, "auto", 0, 0),
        (refcount4, "auto", 0, 0),
        (refcount_budget, "auto", 0, 0),
        (csize_plus, "auto", 0, 0),
        (csize_eof, "auto", 0, 0),
        (snapshot, "auto", 0, 0),
        (base, "auto", 0, 0),
        (child, "auto", 1, 0),
        (child_larger, "auto", 1, 0),
        (grandchild, "auto", 2, 0),
        (raw_child, "auto", 1, 0),
        (alias, "auto", 1, 0),
        (part, "auto", 0, 1),
        (c15, "auto", 15, 0),
    ]
    for image, fmt, depth, partitions in images:
        size, digest = expected_raw(image, tmp)
        rel = image.relative_to(out).as_posix()
        manifest.append(
            f"image {rel} {fmt} {size} {digest} {depth} {partitions}")
    manifest.append(
        "snapshots good/snapshot.qcow2 2 1:1:snap1 2:2:snap2")
    manifest.append(
        f"runtime good/zlib.qcow2 {first_zlib['coffset']} {first_zlib['csize']}")
    manifest.append("reject good/chain/c16.qcow2 auto EINVAL")
    return v3, part


def create_bad_fixtures(qemu_img, qemu_io, out, tmp, v3_template):
    bad = out / "bad"
    bad.mkdir()
    sub = bad / "sub"
    sub.mkdir()

    raw_path = tmp / "bad.raw"
    raw_data = compressible(64 * 1024)
    raw_path.write_bytes(raw_data)
    base = tmp / "base.qcow2"
    run(["qemu-img", "convert", "-f", "raw", "-O", "qcow2",
         "-o", "compat=1.1,cluster_size=4096", str(raw_path), str(base)])
    base_data = base.read_bytes()
    layout = parse_layout(base_data)
    cs = layout["cluster_size"]
    beyond = ((len(base_data) + cs - 1) // cs) * cs

    def write_bad(name, data):
        (bad / name).write_bytes(data)

    write_bad("truncated-header.qcow2", base_data[:64])
    write_bad("truncated-v3-header.qcow2", base_data[:80])
    d = bytearray(base_data)
    d[0:4] = b"NOPE"
    write_bad("bad-magic.qcow2", d)
    d = bytearray(base_data)
    set_u32be(d, 4, 4)
    write_bad("bad-version.qcow2", d)
    d = bytearray(base_data)
    set_u32be(d, 20, 8)
    write_bad("bad-cluster-bits.qcow2", d)
    d = bytearray(base_data)
    set_u32be(d, 100, 100)
    write_bad("bad-header-length.qcow2", d)
    d = bytearray(base_data)
    set_u32be(d, 96, 7)
    write_bad("bad-refcount-order.qcow2", d)
    d = bytearray(base_data)
    set_u32be(d, 32, 1)
    write_bad("bad-crypt.qcow2", d)
    d = bytearray(base_data)
    set_u64be(d, 40, layout["l1_offset"] + 1)
    write_bad("unaligned-l1.qcow2", d)
    d = bytearray(base_data)
    set_u64be(d, 40, beyond)
    write_bad("l1-out-of-range.qcow2", d)
    d = bytearray(base_data)
    set_u64be(d, layout["l1_offset"], QCOW_OFLAG_COPIED | 0x00FFFFFFFFFFFE00)
    write_bad("l1-entry-overflow.qcow2", d)

    l2off = next(off for off, l2 in layout["l2_tables"].items()
                 if any(l2))
    d = bytearray(base_data)
    set_u64be(d, l2off, QCOW_OFLAG_COPIED | beyond)
    write_bad("l2-entry-overflow.qcow2", d)

    dup = tmp / "dup.qcow2"
    run(["qemu-img", "create", "-f", "qcow2",
         "-o", "compat=1.1,cluster_size=4096", str(dup), "4M"])
    run(["qemu-io", "-f", "qcow2", "-c", "write -P 0x11 0 4096",
         "-c", "write -P 0x22 2097152 4096", str(dup)])
    dup_data = bytearray(dup.read_bytes())
    dup_layout = parse_layout(dup_data)
    dup_l1 = [(i, e) for i, e in enumerate(dup_layout["l1"])
              if e & L1E_OFFSET_MASK]
    if len(dup_l1) < 2:
        raise SystemExit("duplicate-l2 fixture has fewer than two L2 tables")
    set_u64be(dup_data, dup_layout["l1_offset"] + dup_l1[1][0] * 8,
              dup_l1[0][1])
    write_bad("duplicate-l2.qcow2", dup_data)

    d = bytearray(base_data)
    set_u64be(d, 48, beyond)
    write_bad("refcount-table-out-of-range.qcow2", d)
    rt_index = next(i for i, v in enumerate(layout["reftable"]) if v)
    d = bytearray(base_data)
    set_u64be(d, layout["reftable_offset"] + rt_index * 8,
              REFT_OFFSET_MASK & beyond)
    write_bad("refcount-entry-out-of-range.qcow2", d)

    cluster = first_data_cluster(layout)
    rc_order = layout["refcount_order"]
    rc_block_bits = layout["cluster_bits"] - (rc_order - 3)
    rc_block_index = cluster >> rc_block_bits
    rc_entry = cluster & ((1 << rc_block_bits) - 1)
    rc_block_off = layout["reftable"][rc_block_index] & REFT_OFFSET_MASK
    d = bytearray(base_data)
    width = 1 << rc_order
    if width == 16:
        struct.pack_into(">H", d, rc_block_off + rc_entry * 2, 0)
    elif width == 8:
        d[rc_block_off + rc_entry] = 0
    elif width == 32:
        struct.pack_into(">I", d, rc_block_off + rc_entry * 4, 0)
    else:
        raise SystemExit("unsupported refcount order for fixture")
    write_bad("refcount-zero.qcow2", d)

    zraw = tmp / "z.raw"
    zraw.write_bytes(b"A" * (64 * 1024))
    zimg = tmp / "z.qcow2"
    run(["qemu-img", "convert", "-c", "-f", "raw", "-O", "qcow2",
         "-o", "compat=1.1,cluster_size=4096", str(zraw), str(zimg)])
    zdata = zimg.read_bytes()
    zlayout = parse_layout(zdata)
    if not zlayout["compressed"]:
        raise SystemExit("compressed fixture has no compressed cluster")
    comp = zlayout["compressed"][0]
    bomb_raw = b"\0" * (8 * zlayout["cluster_size"])
    co = zlib.compressobj(9, zlib.DEFLATED, -12)
    bomb = co.compress(bomb_raw) + co.flush()
    if len(bomb) > comp["csize"]:
        raise SystemExit("compression bomb does not fit fixture cluster")
    d = bytearray(zdata)
    d[comp["coffset"]:comp["coffset"] + comp["csize"]] = (
        bomb + bytes(comp["csize"] - len(bomb)))
    write_bad("decompression-bomb.qcow2", d)
    d = bytearray(zdata)
    d[comp["coffset"]:comp["coffset"] + comp["csize"]] = b"\xff" * comp["csize"]
    write_bad("decompression-corrupt.qcow2", d)
    coffset, used, _ = last_compressed_stream(zdata)
    write_bad("compressed-cut.qcow2", zdata[:coffset + used // 2])
    write_bad("compressed-past-eof.qcow2", zdata[:coffset])

    z1m_raw = tmp / "z1m.raw"
    z1m_raw.write_bytes(compressible(1024 * 1024))
    z1m = tmp / "z1m.qcow2"
    run(["qemu-img", "convert", "-c", "-f", "raw", "-O", "qcow2",
         "-o", "compat=1.1,cluster_size=1048576,compression_type=zstd",
         str(z1m_raw), str(z1m)])
    z1m_data = bytearray(z1m.read_bytes())
    z1m_layout = parse_layout(z1m_data)
    z1m_comp = next((c for c in z1m_layout["compressed"]
                     if c["index"] == 0), None)
    if not z1m_comp:
        raise SystemExit("zstd-empty-frames fixture has no compressed cluster")
    valid_frame = bytes(z1m_data[z1m_comp["coffset"]:
                                 z1m_comp["coffset"] + z1m_comp["csize"]])
    if not valid_frame.startswith(b"\x28\xb5\x2f\xfd"):
        raise SystemExit("zstd fixture frame has no zstd magic")
    payload = EMPTY_ZSTD_FRAME * 65536 + valid_frame
    low = z1m_comp["coffset"] & 511
    nb_sectors = (len(payload) + low + 511) // 512
    csize = nb_sectors * 512 - low
    cs = z1m_layout["cluster_size"]
    if csize > cs + 512:
        raise SystemExit("zstd-empty-frames payload exceeds compressed limit")
    coffset = patch_compressed_entry(z1m_data, z1m_layout, z1m_comp,
                                     nb_sectors)
    extend_compressed_range(z1m_data, coffset, csize)
    z1m_data[coffset:coffset + len(payload)] = payload
    z1m_data[coffset + len(payload):coffset + csize] = (
        b"\0" * (csize - len(payload)))
    write_bad("zstd-empty-frames.qcow2", z1m_data)

    zsmall_raw = tmp / "zsmall.raw"
    zsmall_raw.write_bytes(compressible(4096))
    zsmall = tmp / "zsmall.qcow2"
    run(["qemu-img", "convert", "-c", "-f", "raw", "-O", "qcow2",
         "-o", "compat=1.1,cluster_size=4096,compression_type=zstd",
         str(zsmall_raw), str(zsmall)])
    zsmall_data = bytearray(zsmall.read_bytes())
    zsmall_layout = parse_layout(zsmall_data)
    zsmall_comp = next((c for c in zsmall_layout["compressed"]
                        if c["index"] == 0), None)
    if not zsmall_comp:
        raise SystemExit("zstd-one-byte-frames fixture has no compressed cluster")
    frame_count = 64
    payload = (b"".join(zstd_one_byte_frame(i) for i in range(frame_count)) +
               zstd_rle_frame(4096 - frame_count))
    low = zsmall_comp["coffset"] & 511
    nb_sectors = (len(payload) + low + 511) // 512
    csize = nb_sectors * 512 - low
    coffset = patch_compressed_entry(zsmall_data, zsmall_layout,
                                     zsmall_comp, nb_sectors)
    extend_compressed_range(zsmall_data, coffset, csize)
    zsmall_data[coffset:coffset + len(payload)] = payload
    zsmall_data[coffset + len(payload):coffset + csize] = (
        b"\0" * (csize - len(payload)))
    write_bad("zstd-one-byte-frames.qcow2", zsmall_data)

    snap = tmp / "snap.qcow2"
    shutil.copyfile(base, snap)
    run(["qemu-img", "snapshot", "-c", "snap1", str(snap)])
    run(["qemu-img", "snapshot", "-c", "snap2", str(snap)])
    sdata = snap.read_bytes()
    slayout = parse_layout(sdata)
    write_bad("snapshot-truncated.qcow2",
              sdata[:slayout["snapshots_offset"] + 20])
    d = bytearray(sdata)
    so = slayout["snapshots_offset"]
    set_u16be(d, so + 14, 0xFFFF)
    write_bad("snapshot-bad-name.qcow2", d)

    ca = bad / "cycle-a.qcow2"
    cb = bad / "cycle-b.qcow2"
    run(["qemu-img", "create", "-f", "qcow2",
         "-o", "compat=1.1,cluster_size=4096", str(ca), "64K"])
    run(["qemu-img", "create", "-f", "qcow2",
         "-o", "compat=1.1,cluster_size=4096", str(cb), "64K"])
    patch_backing(ca, "cycle-b.qcow2", "qcow2")
    patch_backing(cb, "cycle-a.qcow2", "qcow2")

    shutil.copyfile(base, bad / "base-copy.qcow2")
    wrong = bad / "wrong-parent-size.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(wrong), "32K"])
    patch_backing(wrong, "base-copy.qcow2", "qcow2")
    # Match the base-copy virtual size so only the format hint fails.
    shutil.copyfile(base, bad / "small-base.qcow2")
    badfmt_img = bad / "bad-backing-format.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(badfmt_img), "64K"])
    patch_backing(badfmt_img, "small-base.qcow2", "vmdk")
    missing_fmt = bad / "missing-backing-format.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(missing_fmt), "256K"])
    patch_backing(missing_fmt, "base-copy.qcow2")
    write_bad("rawbase", pattern(64 * 1024, 0xABCDEF01))
    raw_nofmt = bad / "raw-backing-no-format.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(raw_nofmt), "128K"])
    patch_backing(raw_nofmt, "rawbase")
    block_parent = bad / "block-parent.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(block_parent), "256K"])
    patch_backing(block_parent, "block-node", "qcow2")

    absolute = bad / "absolute-backing.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(absolute), "256K"])
    patch_backing(absolute, "/vdisk-fixtures/good/base.qcow2", "qcow2")
    dotdot = sub / "dotdot.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(dotdot), "256K"])
    patch_backing(dotdot, "../../good/base.qcow2", "qcow2")
    os.symlink("../../good/base.qcow2", sub / "link.qcow2")
    escape = sub / "escape.qcow2"
    run(["qemu-img", "create", "-f", "qcow2", "-o", "compat=1.1",
         str(escape), "256K"])
    patch_backing(escape, "link.qcow2", "qcow2")
    write_bad("raw.bin", pattern(8192, 0xCAFE1234))
    write_bad("ranges-overflow.qcow2", build_ranges_overflow())
    write_bad("ranges-scaled.qcow2", build_ranges_scaled_fixture())
    write_bad("memory-budget.qcow2", build_memory_budget_fixture())

    rejects = [
        ("bad/truncated-header.qcow2", "auto", "EINVAL"),
        ("bad/truncated-v3-header.qcow2", "auto", "EINVAL"),
        ("bad/bad-magic.qcow2", "auto", "EINVAL"),
        ("bad/bad-magic.qcow2", "qcow2", "EINVAL"),
        ("bad/bad-version.qcow2", "auto", "EINVAL"),
        ("bad/bad-cluster-bits.qcow2", "auto", "EINVAL"),
        ("bad/bad-header-length.qcow2", "auto", "EINVAL"),
        ("bad/bad-refcount-order.qcow2", "auto", "EINVAL"),
        ("bad/bad-crypt.qcow2", "auto", "EINVAL"),
        ("bad/unaligned-l1.qcow2", "auto", "EINVAL"),
        ("bad/l1-out-of-range.qcow2", "auto", "EUCLEAN"),
        ("bad/l1-entry-overflow.qcow2", "auto", "EUCLEAN"),
        ("bad/l2-entry-overflow.qcow2", "auto", "EUCLEAN"),
        ("bad/duplicate-l2.qcow2", "auto", "EUCLEAN"),
        ("bad/refcount-table-out-of-range.qcow2", "auto", "EUCLEAN"),
        ("bad/refcount-entry-out-of-range.qcow2", "auto", "EUCLEAN"),
        ("bad/refcount-zero.qcow2", "auto", "EUCLEAN"),
        ("bad/decompression-bomb.qcow2", "auto", "EUCLEAN"),
        ("bad/decompression-corrupt.qcow2", "auto", "EUCLEAN"),
        ("bad/compressed-cut.qcow2", "auto", "EUCLEAN"),
        ("bad/compressed-past-eof.qcow2", "auto", "EUCLEAN"),
        ("bad/zstd-empty-frames.qcow2", "auto", "EUCLEAN"),
        ("bad/zstd-one-byte-frames.qcow2", "auto", "EUCLEAN"),
        ("bad/ranges-overflow.qcow2", "auto", "EFBIG"),
        ("bad/memory-budget.qcow2", "auto", "EFBIG"),
        ("bad/snapshot-truncated.qcow2", "auto", "EUCLEAN"),
        ("bad/snapshot-bad-name.qcow2", "auto", "EUCLEAN"),
        ("bad/cycle-a.qcow2", "auto", "EUCLEAN"),
        ("bad/wrong-parent-size.qcow2", "auto", "EINVAL"),
        ("bad/bad-backing-format.qcow2", "auto", "EINVAL"),
        ("bad/missing-backing-format.qcow2", "auto", "EINVAL"),
        ("bad/raw-backing-no-format.qcow2", "auto", "EINVAL"),
        ("bad/absolute-backing.qcow2", "auto", "EINVAL"),
        ("bad/sub/dotdot.qcow2", "auto", "EINVAL"),
        ("bad/sub/escape.qcow2", "auto", "EINVAL"),
        ("bad/raw.bin", "auto", "EINVAL"),
        ("bad/raw.bin", "qcow2", "EINVAL"),
    ]
    return base_data, layout, rejects


def create_fuzz_corpus(out, base_data, layout):
    fuzz = out / "fuzz"
    fuzz.mkdir()
    cs = layout["cluster_size"]
    beyond = ((len(base_data) + cs - 1) // cs) * cs
    l1off = layout["l1_offset"]
    rtoff = layout["reftable_offset"]
    l2offs = [off for off, l2 in layout["l2_tables"].items() if any(l2)]
    rt_index = next(i for i, v in enumerate(layout["reftable"]) if v)
    lines = []
    for i in range(64):
        rng = random.Random(0x5D15C0DE + i)
        d = bytearray(base_data)
        cls = i % 16
        if cls == 0:
            magic = rng.randrange(0, 1 << 32)
            if magic == QCOW_MAGIC:
                magic ^= 1
            set_u32be(d, 0, magic)
        elif cls == 1:
            set_u32be(d, 4, rng.choice([0, 1, 4, 5, 0xFFFFFFFF]))
        elif cls == 2:
            set_u32be(d, 20, rng.choice(list(range(0, 9)) +
                                        list(range(22, 32))))
        elif cls == 3:
            set_u32be(d, 100, rng.choice([0, 103, cs + 1, 0xFFFFFFFF]))
        elif cls == 4:
            set_u32be(d, 96, rng.randrange(7, 256))
        elif cls == 5:
            set_u32be(d, 32, rng.choice([1, 2, 3, 0xFFFFFFFF]))
        elif cls == 6:
            set_u32be(d, 36, rng.choice([0, max(layout["l1_size"] - 1, 0),
                                         0xFFFFFFFF, 0x00400001]))
        elif cls == 7:
            set_u64be(d, 40, rng.choice([l1off + 1, beyond, 0]))
        elif cls == 8:
            set_u64be(d, 48, rng.choice([rtoff + 1, beyond, 0]))
        elif cls == 9:
            set_u32be(d, 56, rng.choice([0, 0xFFFFFFFF,
                                         (8 * 1024 * 1024 // cs) + 1]))
        elif cls == 10:
            set_u32be(d, 60, rng.randrange(1, 128))
            set_u64be(d, 64, rng.choice([1, beyond, 0]))
        elif cls == 11:
            set_u64be(d, 72, rng.choice([1 << 2, 1 << 4, 1 << 1,
                                         1 << rng.randrange(20, 63)]))
        elif cls == 12:
            set_u64be(d, 8, rng.choice([cs + 1, beyond + 8, 0xFFFFFFFF]))
            set_u32be(d, 16, rng.randrange(1, 1 << 20))
        else:
            if cls == 13:
                set_u64be(d, l1off, rng.choice([
                    QCOW_OFLAG_COPIED | beyond, beyond + 1,
                    0x00FFFFFFFFFFFE00 | QCOW_OFLAG_COMPRESSED]))
            elif cls == 14 and l2offs:
                set_u64be(d, l2offs[0], rng.choice([
                    QCOW_OFLAG_COPIED | beyond, beyond + 1,
                    QCOW_OFLAG_ZERO | QCOW_OFLAG_COPIED | beyond]))
            else:
                set_u64be(d, rtoff + rt_index * 8, rng.choice([
                    beyond, REFT_OFFSET_MASK & beyond, beyond + 1]))
        name = f"fuzz-{i:03d}.qcow2"
        (fuzz / name).write_bytes(d)
        lines.append(f"fuzz fuzz/{name} auto EINVAL,EUCLEAN")
    for i in range(8):
        rng = random.Random(0xF0220 + i)
        size = rng.choice([16, 64, 512, 4096, 8192])
        data = bytes(rng.randrange(0, 256) for _ in range(size))
        name = f"random-{i:03d}.bin"
        (fuzz / name).write_bytes(data)
        lines.append(f"fuzz fuzz/{name} auto EINVAL")
    return lines


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: vdisk-fixtures.py <output-dir>")
    if not shutil.which("qemu-img") or not shutil.which("qemu-io"):
        raise SystemExit("qemu-img and qemu-io are required")
    out = Path(sys.argv[1]).resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    manifest = ["# vdisk-fixtures v1"]
    with tempfile.TemporaryDirectory(dir=out) as tmpname:
        tmp = Path(tmpname)
        v3, _ = create_raw_fixtures("qemu-img", "qemu-io", out, tmp, manifest)
        base_data, layout, rejects = create_bad_fixtures(
            "qemu-img", "qemu-io", out, tmp, v3)
        for rel, fmt, errs in rejects:
            manifest.append(f"reject {rel} {fmt} {errs}")
        manifest.append("attach bad/ranges-scaled.qcow2 qcow2")
        manifest.extend(create_fuzz_corpus(out, base_data, layout))
    (out / "manifest.txt").write_text("\n".join(manifest) + "\n")


if __name__ == "__main__":
    main()

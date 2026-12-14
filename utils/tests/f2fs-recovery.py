#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Verify F2FS roll-forward and orphan recovery against mkfs.f2fs images."""

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import stat
import struct
import subprocess
import sys
import zlib


BLOCK = 4096
F2FS_MAGIC = 0xF2F52010
CP_UMOUNT = 0x00000001
CP_ORPHAN = 0x00000002
CP_COMPACT = 0x00000004
CP_CRC_RECOVERY = 0x00000040
CP_NOCRC_RECOVERY = 0x00000200
CP_LARGE_NAT = 0x00000400
NODE_COLD = 0x1
NODE_FSYNC = 0x2
NODE_DENT = 0x4
F2FS_SUMMARY_SIZE = 7
F2FS_SUM_JOURNAL_SIZE = 507
F2FS_SUM_TYPE = 4091
F2FS_SUM_JOURNAL_OFFSET = 3584
UUID = "3a725871-8540-4b39-aec7-2f487d2ab444"


def le16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def le32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def le64(data, offset):
    return struct.unpack_from("<Q", data, offset)[0]


def put16(data, offset, value):
    struct.pack_into("<H", data, offset, value)


def put32(data, offset, value):
    struct.pack_into("<I", data, offset, value)


def put64(data, offset, value):
    struct.pack_into("<Q", data, offset, value)


def f2fs_crc32(seed, data):
    return (zlib.crc32(data, seed ^ 0xFFFFFFFF) ^ 0xFFFFFFFF) & 0xFFFFFFFF


def checkpoint_crc(block):
    offset = le32(block, 164)
    if offset < 192 or offset > 4092:
        return False
    crc = f2fs_crc32(F2FS_MAGIC, block[:offset])
    if offset < 4092:
        crc = f2fs_crc32(crc, block[offset + 4:])
    return le32(block, offset) == crc


def checkpoint_crc_value(block):
    return le32(block, le32(block, 164))


def bit_test(bitmap, bit):
    return bool(bitmap[bit // 8] & (0x80 >> (bit % 8)))


def inode_checksum(uuid, block):
    data = bytearray(block)
    data[368:372] = b"\0" * 4
    crc = f2fs_crc32(0xFFFFFFFF, uuid)
    crc = f2fs_crc32(crc, data[4076:4080])
    crc = f2fs_crc32(crc, data[68:72])
    return f2fs_crc32(crc, bytes(data))


def run(args, log=None, accepted=(0,), timeout=180):
    if log is None:
        result = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL, timeout=timeout, check=False)
        output = result.stdout.decode(errors="replace")
    else:
        with log.open("wb") as stream:
            result = subprocess.run(args, stdout=stream, stderr=subprocess.STDOUT,
                                    stdin=subprocess.DEVNULL, timeout=timeout, check=False)
        output = log.read_text(errors="replace")
    if result.returncode not in accepted:
        raise RuntimeError(f"{args[0]} exited {result.returncode}" +
                           (f", see {log}" if log else f": {output[-2000:]}"))
    return output


class F2fsImage:
    def __init__(self, path):
        self.path = Path(path)
        self.superblock = self.read(1024, 3072)
        if le32(self.superblock, 0) != F2FS_MAGIC:
            raise RuntimeError("missing F2FS superblock magic")
        self.block_count = le64(self.superblock, 36)
        self.segment_count = le32(self.superblock, 48)
        self.segment_count_ckpt = le32(self.superblock, 52)
        self.segment_count_sit = le32(self.superblock, 56)
        self.segment_count_nat = le32(self.superblock, 60)
        self.segment_count_ssa = le32(self.superblock, 64)
        self.segment_count_main = le32(self.superblock, 68)
        self.cp_blkaddr = le32(self.superblock, 76)
        self.sit_blkaddr = le32(self.superblock, 80)
        self.nat_blkaddr = le32(self.superblock, 84)
        self.ssa_blkaddr = le32(self.superblock, 88)
        self.main_blkaddr = le32(self.superblock, 92)
        self.root_ino = le32(self.superblock, 96)
        self.uuid = self.superblock[108:124]
        self.cp_payload = le32(self.superblock, 1664)
        self.feature = le32(self.superblock, 2180)
        self.sit_blocks = (self.segment_count_sit // 2) * 512
        self.nat_blocks = (self.segment_count_nat // 2) * 512
        self.max_nid = self.nat_blocks * 455
        self.select_checkpoint()
        self.load_checkpoint_data()

    def read(self, offset, size):
        with self.path.open("rb") as stream:
            stream.seek(offset)
            data = stream.read(size)
        if len(data) != size:
            raise RuntimeError(f"short read at {offset:#x}, wanted {size}, got {len(data)}")
        return data

    def write(self, offset, data):
        with self.path.open("r+b") as stream:
            stream.seek(offset)
            stream.write(data)

    def select_checkpoint(self):
        candidates = []
        for index in range(2):
            start = self.cp_blkaddr + index * 512
            first = self.read(start * BLOCK, BLOCK)
            if not checkpoint_crc(first):
                continue
            total = le32(first, 136)
            start_sum = le32(first, 140)
            flags = le32(first, 132)
            if (total <= 2 or total > 512 or self.cp_payload >= total - 2 or
                    start_sum < self.cp_payload + 1 or start_sum >= total - 1 or
                    flags & 0x8):
                continue
            last_addr = start + total - 1
            if last_addr >= self.block_count:
                continue
            last = self.read(last_addr * BLOCK, BLOCK)
            if not checkpoint_crc(last) or le64(last, 0) != le64(first, 0):
                continue
            candidates.append((le64(first, 0), index, start, first, last, total,
                               start_sum, flags))
        if not candidates:
            raise RuntimeError("no valid F2FS checkpoint")
        if len(candidates) == 2:
            chosen = candidates[1] if candidates[0][0] == candidates[1][0] else \
                max(candidates, key=lambda item: item[0])
        else:
            chosen = candidates[0]
        (self.cp_version, self.cp_index, self.cp_start, self.cp_block,
         self.cp_footer, self.cp_total, self.cp_start_sum, self.cp_flags) = chosen
        self.cp_block_crc = checkpoint_crc_value(self.cp_block)

    def load_checkpoint_data(self):
        payload_blocks = self.read(self.cp_start * BLOCK, (self.cp_payload + 1) * BLOCK)
        self.sit_size = le32(self.cp_block, 156)
        self.nat_size = le32(self.cp_block, 160)
        if self.cp_flags & CP_LARGE_NAT:
            self.nat_bitmap = payload_blocks[196:196 + self.nat_size]
            self.sit_bitmap = payload_blocks[196 + self.nat_size:
                                              196 + self.nat_size + self.sit_size]
        elif self.cp_payload:
            self.nat_bitmap = payload_blocks[192:192 + self.nat_size]
            self.sit_bitmap = payload_blocks[BLOCK:BLOCK + self.sit_size]
        else:
            self.sit_bitmap = payload_blocks[192:192 + self.sit_size]
            self.nat_bitmap = payload_blocks[192 + self.sit_size:
                                              192 + self.sit_size + self.nat_size]
        if self.cp_flags & CP_COMPACT:
            summary = self.read((self.cp_start + self.cp_start_sum) * BLOCK, BLOCK)
            nat_journal = summary[:507]
            sit_journal = summary[507:1014]
        else:
            base = 6 if self.cp_flags & (CP_UMOUNT | 0x20) else 3
            hot_addr = self.cp_start + self.cp_total - base - 1
            hot = self.read(hot_addr * BLOCK, BLOCK)
            cold = self.read((hot_addr + 2) * BLOCK, BLOCK)
            nat_journal = hot[3584:4091]
            sit_journal = cold[3584:4091]
        self.nat_journal = {}
        count = le16(nat_journal, 0)
        for index in range(count):
            entry = nat_journal[2 + index * 13:2 + (index + 1) * 13]
            self.nat_journal[le32(entry, 0)] = (entry[4], le32(entry, 5), le32(entry, 9))
        self.sit_journal = {}
        count = le16(sit_journal, 0)
        for index in range(count):
            entry = sit_journal[2 + index * 78:2 + (index + 1) * 78]
            self.sit_journal[le32(entry, 0)] = (le16(entry, 4), entry[6:70],
                                                le64(entry, 70))
        self.cur_node_seg = [le32(self.cp_block, 36 + 4 * index) for index in range(3)]
        self.cur_node_off = [le16(self.cp_block, 68 + 2 * index) for index in range(3)]
        self.cur_data_seg = [le32(self.cp_block, 84 + 4 * index) for index in range(3)]
        self.cur_data_off = [le16(self.cp_block, 116 + 2 * index) for index in range(3)]

    def nat_lookup(self, nid):
        if nid in self.nat_journal:
            return self.nat_journal[nid]
        block_offset = nid // 455
        address = self.nat_blkaddr + (block_offset << 1) - (block_offset & 511)
        if bit_test(self.nat_bitmap, block_offset):
            address += 512
        block = self.read(address * BLOCK, BLOCK)
        offset = (nid % 455) * 9
        return block[offset], le32(block, offset + 1), le32(block, offset + 5)

    def sit_lookup(self, segno):
        if segno in self.sit_journal:
            return self.sit_journal[segno]
        block_offset = segno // 55
        address = self.sit_blkaddr + block_offset
        if bit_test(self.sit_bitmap, block_offset):
            address += self.sit_blocks
        block = self.read(address * BLOCK, BLOCK)
        offset = (segno % 55) * 74
        return le16(block, offset), block[offset + 2:offset + 66], le64(block, offset + 66)

    def next_free_block(self, segment, start_offset):
        vblocks, valid, _ = self.sit_lookup(segment)
        del vblocks
        for offset in range(start_offset, 512):
            if not bit_test(valid, offset):
                return self.main_blkaddr + segment * 512 + offset
        raise RuntimeError(f"segment {segment} has no free block from {start_offset}")

    def node_cp_version(self, flags=None):
        flags = self.cp_flags if flags is None else flags
        value = self.cp_version
        if flags & CP_CRC_RECOVERY:
            value |= checkpoint_crc_value(self.cp_block) << 32
        return value


def create_base_image(image, files):
    tree = image.with_suffix(".tree")
    tree.mkdir()
    for name, content in files.items():
        path = tree / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
    with image.open("xb") as stream:
        stream.truncate(96 << 20)
    run(["mkfs.f2fs", "-q", "-f", "-U", UUID,
         "-O", "extra_attr,inode_checksum,flexible_inline_xattr", image])
    run(["sload.f2fs", "-f", tree, image], accepted=(0, 1))
    shutil.rmtree(tree)
    fsck_clean(image, image.with_suffix(".base-fsck.log"))


def fsck_clean(image, log):
    output = run(["fsck.f2fs", "-f", "--dry-run", image], log)
    if "[Fail" in output or "[ASSERT" in output or "other corrupted bugs" not in output:
        raise RuntimeError(f"fsck did not confirm a clean image, see {log}")
    return output


def inode_layout(block):
    extra = 0
    xattrs = 0
    if block[3] & 0x20:
        extra = le16(block, 360)
    if le16(block, 362):
        xattrs = le16(block, 362)
    return extra, xattrs, 923 - extra // 4 - xattrs


def root_entries(img):
    version, ino, block = img.nat_lookup(img.root_ino)
    if ino != img.root_ino or not block:
        raise RuntimeError("root inode is missing")
    raw = img.read(block * BLOCK, BLOCK)
    extra, _, _ = inode_layout(raw)
    dirblk = le32(raw, 360 + extra)
    data = img.read(dirblk * BLOCK, BLOCK)
    entries = {}
    cursor = 0
    while cursor < 214:
        slot = cursor
        cursor += 1
        if not (data[slot // 8] & (1 << (slot % 8))):
            continue
        offset = 30 + slot * 11
        entry_ino = le32(data, offset + 4)
        length = le16(data, offset + 8)
        if not length:
            continue
        name_offset = 30 + 214 * 11 + slot * 8
        name = data[name_offset:name_offset + length].decode()
        entries[name] = entry_ino
        cursor = slot + (length + 7) // 8
    return entries


def patch_fsync_inode(image):
    img = F2fsImage(image)
    version, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    block = bytearray(img.read(inode_block * BLOCK, BLOCK))
    extra, _, _ = inode_layout(block)
    data0 = img.next_free_block(img.cur_data_seg[1], img.cur_data_off[1])
    data1 = img.next_free_block(img.cur_data_seg[1], data0 - img.main_blkaddr -
                                img.cur_data_seg[1] * 512 + 1)
    node = img.next_free_block(img.cur_node_seg[1], img.cur_node_off[1])
    img.write(data0 * BLOCK, bytes((index * 19 + 7) & 0xFF for index in range(BLOCK)))
    img.write(data1 * BLOCK, bytes((index * 37 + 11) & 0xFF for index in range(BLOCK)))
    put32(block, 360 + extra, data0)
    put32(block, 360 + extra + 4, data1)
    put64(block, 16, 8192)
    put64(block, 24, 3)
    block[348:360] = b"\0" * 12
    put32(block, 4072, 4)
    put32(block, 4076, 4)
    put32(block, 4080, NODE_COLD | NODE_FSYNC)
    put64(block, 4084, img.node_cp_version())
    put32(block, 4092, node + 1)
    if img.feature & 0x20:
        put32(block, 368, 0)
        put32(block, 368, inode_checksum(img.uuid, block))
    img.write(node * BLOCK, block)


def patch_truncate_inode(image):
    img = F2fsImage(image)
    version, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    block = bytearray(img.read(inode_block * BLOCK, BLOCK))
    extra, _, _ = inode_layout(block)
    data = img.next_free_block(img.cur_data_seg[1], img.cur_data_off[1])
    node = img.next_free_block(img.cur_node_seg[1], img.cur_node_off[1])
    img.write(data * BLOCK, bytes((index * 29 + 5) & 0xFF for index in range(BLOCK)))
    put32(block, 360 + extra, data)
    put32(block, 360 + extra + 4, 0)
    put64(block, 16, BLOCK)
    put64(block, 24, 2)
    block[348:360] = b"\0" * 12
    put32(block, 4072, 4)
    put32(block, 4076, 4)
    put32(block, 4080, NODE_COLD | NODE_FSYNC)
    put64(block, 4084, img.node_cp_version())
    put32(block, 4092, node + 1)
    if img.feature & 0x20:
        put32(block, 368, 0)
        put32(block, 368, inode_checksum(img.uuid, block))
    img.write(node * BLOCK, block)


def patch_dnode_inode(image):
    img = F2fsImage(image)
    version, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    block = bytearray(img.read(inode_block * BLOCK, BLOCK))
    _, _, direct = inode_layout(block)
    node_seg, node_off = img.cur_node_seg[1], img.cur_node_off[1]
    node = img.next_free_block(node_seg, node_off)
    dnode = img.next_free_block(node_seg, node - img.main_blkaddr - node_seg * 512 + 1)
    data = img.next_free_block(img.cur_data_seg[1], img.cur_data_off[1])
    img.write(data * BLOCK, bytes((index * 43 + 17) & 0xFF for index in range(BLOCK)))
    for dnode_nid in range(5, 32):
        if not img.nat_lookup(dnode_nid)[2]:
            break
    else:
        raise RuntimeError("no free dnode nid")
    put64(block, 16, (direct + 1) * BLOCK)
    put64(block, 24, 5)
    block[348:360] = b"\0" * 12
    put32(block, 4072, 4)
    put32(block, 4076, 4)
    put32(block, 4080, NODE_COLD | NODE_FSYNC)
    put64(block, 4084, img.node_cp_version())
    put32(block, 4092, dnode)
    if img.feature & 0x20:
        put32(block, 368, 0)
        put32(block, 368, inode_checksum(img.uuid, block))
    dn = bytearray(BLOCK)
    put32(dn, 0, data)
    put32(dn, 4072, dnode_nid)
    put32(dn, 4076, 4)
    put32(dn, 4080, (1 << 3) | NODE_COLD | NODE_FSYNC)
    put64(dn, 4084, img.node_cp_version())
    put32(dn, 4092, dnode + 1)
    img.write(dnode * BLOCK, dn)
    img.write(node * BLOCK, block)


def patch_xattr_inode(image):
    img = F2fsImage(image)
    version, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    block = bytearray(img.read(inode_block * BLOCK, BLOCK))
    node_seg, node_off = img.cur_node_seg[1], img.cur_node_off[1]
    node = img.next_free_block(node_seg, node_off)
    xattr = img.next_free_block(node_seg, node - img.main_blkaddr - node_seg * 512 + 1)
    for xattr_nid in range(5, 32):
        if not img.nat_lookup(xattr_nid)[2]:
            break
    else:
        raise RuntimeError("no free xattr nid")
    xb = bytearray(BLOCK)
    put32(xb, 0, 0xF2F52011)
    put32(xb, 4, 1)
    xb[24] = 1
    xb[25] = len(b"test")
    put16(xb, 26, len(b"hello"))
    xb[28:32] = b"test"
    xb[32:37] = b"hello"
    put32(xb, 4072, xattr_nid)
    put32(xb, 4076, 4)
    put32(xb, 4080, (0x1FFFFFFF << 3) | NODE_COLD | NODE_FSYNC)
    put64(xb, 4084, img.node_cp_version())
    put32(xb, 4092, xattr + 1)
    put32(block, 76, xattr_nid)
    put64(block, 24, 4)
    block[348:360] = b"\0" * 12
    put32(block, 4072, 4)
    put32(block, 4076, 4)
    put32(block, 4080, NODE_COLD | NODE_FSYNC)
    put64(block, 4084, img.node_cp_version())
    put32(block, 4092, xattr)
    if img.feature & 0x20:
        put32(block, 368, 0)
        put32(block, 368, inode_checksum(img.uuid, block))
    img.write(xattr * BLOCK, xb)
    img.write(node * BLOCK, block)


def patch_dir_inode(image):
    img = F2fsImage(image)
    version, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    template = img.read(inode_block * BLOCK, BLOCK)
    _, xattrs, _ = inode_layout(template)
    new_ino = 5
    if img.nat_lookup(new_ino)[2]:
        raise RuntimeError("inode 5 is already allocated")
    data = img.next_free_block(img.cur_data_seg[1], img.cur_data_off[1])
    node = img.next_free_block(img.cur_node_seg[1], img.cur_node_off[1])
    db = bytearray(BLOCK)
    db[0] = 0x03
    put32(db, 30, 0)
    put32(db, 34, new_ino)
    put16(db, 38, 1)
    db[40] = 2
    db[30 + 214 * 11] = ord(".")
    put32(db, 41, 0)
    put32(db, 45, img.root_ino)
    put16(db, 49, 2)
    db[51] = 2
    db[30 + 214 * 11 + 8] = ord(".")
    db[30 + 214 * 11 + 9] = ord(".")
    block = bytearray(BLOCK)
    put16(block, 0, 0o040755)
    block[2] = 0
    block[3] = template[3]
    put32(block, 4, 0)
    put32(block, 8, 0)
    put32(block, 12, 2)
    put64(block, 16, BLOCK)
    put64(block, 24, 2)
    block[32:68] = template[32:68]
    put32(block, 72, 1)
    put32(block, 76, 0)
    put32(block, 80, 0)
    put32(block, 84, img.root_ino)
    put32(block, 88, len(b"newdir"))
    block[92:92 + len(b"newdir")] = b"newdir"
    block[347] = 0
    block[348:360] = b"\0" * 12
    put16(block, 360, 12)
    put16(block, 362, xattrs)
    put32(block, 364, 0)
    put32(block, 368, 0)
    block[372:4052] = b"\0" * (4052 - 372)
    put32(block, 372, data)
    put32(block, 4052 + 16, 0)
    put32(block, 4072, new_ino)
    put32(block, 4076, new_ino)
    put32(block, 4080, NODE_COLD | NODE_FSYNC | NODE_DENT)
    put64(block, 4084, img.node_cp_version())
    put32(block, 4092, node + 1)
    if img.feature & 0x20:
        put32(block, 368, 0)
        put32(block, 368, inode_checksum(img.uuid, block))
    img.write(data * BLOCK, db)
    img.write(node * BLOCK, block)


def patch_rename_inode(image):
    img = F2fsImage(image)
    entries = root_entries(img)
    if "plain" not in entries or "stale" not in entries:
        raise RuntimeError("seed names are missing from the root directory")
    ino = entries["plain"]
    version, nat_ino, inode_block = img.nat_lookup(ino)
    if nat_ino != ino or not inode_block:
        raise RuntimeError("seed plain inode is missing from NAT")
    block = bytearray(img.read(inode_block * BLOCK, BLOCK))
    node = img.next_free_block(img.cur_node_seg[1], img.cur_node_off[1])
    put32(block, 12, 2)
    put32(block, 84, img.root_ino)
    put32(block, 88, len(b"stale"))
    block[92:92 + 255] = b"\0" * 255
    block[92:92 + len(b"stale")] = b"stale"
    block[348:360] = b"\0" * 12
    put32(block, 4072, ino)
    put32(block, 4076, ino)
    put32(block, 4080, NODE_COLD | NODE_FSYNC | NODE_DENT)
    put64(block, 4084, img.node_cp_version())
    put32(block, 4092, node + 1)
    if img.feature & 0x20:
        put32(block, 368, 0)
        put32(block, 368, inode_checksum(img.uuid, block))
    img.write(node * BLOCK, block)


def patch_new_inode(image):
    img = F2fsImage(image)
    version, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    template = img.read(inode_block * BLOCK, BLOCK)
    extra, xattrs, direct = inode_layout(template)
    new_ino = 5
    if img.nat_lookup(new_ino)[2]:
        raise RuntimeError("inode 5 is already allocated")
    data = img.next_free_block(img.cur_data_seg[1], img.cur_data_off[1])
    node = img.next_free_block(img.cur_node_seg[1], img.cur_node_off[1])
    img.write(data * BLOCK, bytes((index * 73 + 19) & 0xFF for index in range(BLOCK)))
    block = bytearray(BLOCK)
    put16(block, 0, 0o100644)
    block[2] = 0
    block[3] = template[3]
    put32(block, 4, 0)
    put32(block, 8, 0)
    put32(block, 12, 1)
    put64(block, 16, BLOCK)
    put64(block, 24, 2)
    block[32:68] = template[32:68]
    put32(block, 76, 0)
    put32(block, 80, 0)
    put32(block, 84, img.root_ino)
    put32(block, 88, len(b"fresh"))
    block[92:92 + len(b"fresh")] = b"fresh"
    block[347] = 0
    block[348:360] = b"\0" * 12
    put16(block, 360, 12)
    put16(block, 362, xattrs)
    put32(block, 364, 0)
    put32(block, 368, 0)
    block[372:4052] = b"\0" * (4052 - 372)
    put32(block, 372, data)
    put32(block, 4052 + 16, 0)
    put32(block, 4072, new_ino)
    put32(block, 4076, new_ino)
    put32(block, 4080, NODE_COLD | NODE_FSYNC | NODE_DENT)
    put64(block, 4084, img.node_cp_version())
    put32(block, 4092, node + 1)
    if img.feature & 0x20:
        put32(block, 368, 0)
        put32(block, 368, inode_checksum(img.uuid, block))
    del extra, direct
    img.write(node * BLOCK, block)


def set_node_footer(block, nid, ino, ofs, flags, version, next_block):
    put32(block, 4072, nid)
    put32(block, 4076, ino)
    put32(block, 4080, ((ofs << 3) | flags) & 0xFFFFFFFF)
    put64(block, 4084, version)
    put32(block, 4092, next_block)


def refresh_inode_checksum(img, block):
    if img.feature & 0x20:
        put32(block, 368, 0)
        put32(block, 368, inode_checksum(img.uuid, block))


def first_free_nid(img, start=5):
    for nid in range(start, 64):
        if not img.nat_lookup(nid)[2]:
            return nid
    raise RuntimeError("no free node id")


def warm_node_blocks(img, count):
    segment, offset = img.cur_node_seg[1], img.cur_node_off[1]
    base = img.main_blkaddr + segment * 512
    blocks = []
    cursor = offset
    for _ in range(count):
        block = img.next_free_block(segment, cursor)
        blocks.append(block)
        cursor = block - base + 1
    return blocks


def warm_data_blocks(img, count):
    segment, offset = img.cur_data_seg[1], img.cur_data_off[1]
    base = img.main_blkaddr + segment * 512
    blocks = []
    cursor = offset
    for _ in range(count):
        block = img.next_free_block(segment, cursor)
        blocks.append(block)
        cursor = block - base + 1
    return blocks


def inode_data_blocks(image, ino=4):
    img = F2fsImage(image)
    _, nat_ino, block = img.nat_lookup(ino)
    if nat_ino != ino or not block:
        raise RuntimeError(f"seed inode {ino} is missing")
    raw = img.read(block * BLOCK, BLOCK)
    extra, _, direct = inode_layout(raw)
    return [le32(raw, 360 + extra + index * 4)
            for index in range(min(direct, 2))]


def new_inode_page(img, template, ino, data_block, name, version, next_block):
    extra, xattrs, _ = inode_layout(template)
    block = bytearray(BLOCK)
    put16(block, 0, 0o100644)
    block[3] = template[3]
    put32(block, 12, 1)
    put64(block, 16, BLOCK)
    put64(block, 24, 2)
    block[32:68] = template[32:68]
    put32(block, 76, 0)
    put32(block, 80, 0)
    put32(block, 84, img.root_ino)
    put32(block, 88, len(name))
    block[92:92 + len(name)] = name
    block[347] = 0
    block[348:360] = b"\0" * 12
    put16(block, 360, extra)
    put16(block, 362, xattrs)
    put32(block, 364, 0)
    put32(block, 368, 0)
    block[360 + extra:4052] = b"\0" * (4052 - 360 - extra)
    put32(block, 360 + extra, data_block)
    set_node_footer(block, ino, ino, 0, NODE_COLD | NODE_FSYNC | NODE_DENT,
                    version, next_block)
    refresh_inode_checksum(img, block)
    return block


def patch_chain_fsync_inode(image, flags_inode, flags_dnode, dnode_first=False):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    extra, _, direct = inode_layout(inode)
    if direct != 870:
        raise RuntimeError(f"unexpected direct address count {direct}")
    first_node, second_node = warm_node_blocks(img, 2)
    if dnode_first:
        dnode_node, inode_node = first_node, second_node
    else:
        inode_node, dnode_node = first_node, second_node
    data = warm_data_blocks(img, 1)[0]
    img.write(data * BLOCK, bytes((index * 43 + 17) & 0xFF for index in range(BLOCK)))
    dn = bytearray(BLOCK)
    put32(dn, 0, data)
    set_node_footer(dn, first_free_nid(img), 4, 1, flags_dnode,
                    img.node_cp_version(), inode_node if dnode_first else 0)
    put64(inode, 16, (direct + 1) * BLOCK)
    inode[348:360] = b"\0" * 12
    set_node_footer(inode, 4, 4, 0, flags_inode, img.node_cp_version(),
                    0 if dnode_first else dnode_node)
    refresh_inode_checksum(img, inode)
    img.write(inode_node * BLOCK, inode)
    img.write(dnode_node * BLOCK, dn)


def patch_unmarked_dnode(image):
    patch_chain_fsync_inode(image, NODE_COLD | NODE_FSYNC, NODE_COLD, True)


def patch_unmarked_inode(image):
    patch_chain_fsync_inode(image, NODE_COLD, NODE_COLD | NODE_FSYNC)


def patch_after_mark(image):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    extra, _, direct = inode_layout(inode)
    if direct != 870:
        raise RuntimeError(f"unexpected direct address count {direct}")
    inode_node, dnode_node, guard_node = warm_node_blocks(img, 3)
    data = warm_data_blocks(img, 1)[0]
    img.write(data * BLOCK, bytes((index * 43 + 17) & 0xFF for index in range(BLOCK)))
    version = img.node_cp_version()
    dn = bytearray(BLOCK)
    put32(dn, 0, data)
    set_node_footer(dn, first_free_nid(img), 4, 1, NODE_COLD, version, guard_node)
    guard = bytearray(BLOCK)
    set_node_footer(guard, first_free_nid(img), 5, 1, NODE_COLD | NODE_FSYNC,
                    version, 0)
    put64(inode, 16, (direct + 1) * BLOCK)
    inode[348:360] = b"\0" * 12
    set_node_footer(inode, 4, 4, 0, NODE_COLD | NODE_FSYNC, version, dnode_node)
    refresh_inode_checksum(img, inode)
    img.write(inode_node * BLOCK, inode)
    img.write(dnode_node * BLOCK, dn)
    img.write(guard_node * BLOCK, guard)


def patch_dind(image):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    extra, _, direct = inode_layout(inode)
    if extra != 12 or direct != 870:
        raise RuntimeError("unexpected seed inode layout")
    nids = 1018
    noffset = 7 + 2 * nids
    logical = direct + (2 + 2 * nids) * nids
    inode_node, dnode_node = warm_node_blocks(img, 2)
    data = warm_data_blocks(img, 1)[0]
    img.write(data * BLOCK, bytes((index * 43 + 17) & 0xFF for index in range(BLOCK)))
    dn = bytearray(BLOCK)
    put32(dn, 0, data)
    set_node_footer(dn, first_free_nid(img), 4, noffset, NODE_COLD | NODE_FSYNC,
                    img.node_cp_version(), 0)
    put64(inode, 16, (logical + 1) * BLOCK)
    inode[348:360] = b"\0" * 12
    set_node_footer(inode, 4, 4, 0, NODE_COLD | NODE_FSYNC,
                    img.node_cp_version(), dnode_node)
    refresh_inode_checksum(img, inode)
    img.write(inode_node * BLOCK, inode)
    img.write(dnode_node * BLOCK, dn)


def patch_same_name(image):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    template = img.read(inode_block * BLOCK, BLOCK)
    if img.nat_lookup(5)[2] or img.nat_lookup(6)[2]:
        raise RuntimeError("new inode numbers are already allocated")
    block_a, block_b = warm_node_blocks(img, 2)
    data_a, data_b = warm_data_blocks(img, 2)
    img.write(data_a * BLOCK, bytes((index * 31 + 3) & 0xFF for index in range(BLOCK)))
    img.write(data_b * BLOCK, bytes((index * 47 + 13) & 0xFF for index in range(BLOCK)))
    version = img.node_cp_version()
    inode_a = new_inode_page(img, template, 5, data_a, b"same", version, block_b)
    inode_b = new_inode_page(img, template, 6, data_b, b"same", version, 0)
    img.write(block_a * BLOCK, inode_a)
    img.write(block_b * BLOCK, inode_b)


def patch_cycle(image):
    img = F2fsImage(image)
    block_a, block_b = warm_node_blocks(img, 2)
    version = img.node_cp_version()
    node = bytearray(BLOCK)
    set_node_footer(node, 4, 4, 1, NODE_COLD | NODE_FSYNC, version, block_b)
    img.write(block_a * BLOCK, node)
    set_node_footer(node, 4, 4, 1, NODE_COLD | NODE_FSYNC, version, block_a)
    img.write(block_b * BLOCK, node)


def patch_encrypted_fsync(image):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    block = bytearray(img.read(inode_block * BLOCK, BLOCK))
    extra, _, _ = inode_layout(block)
    data0, data1 = warm_data_blocks(img, 2)
    node = warm_node_blocks(img, 1)[0]
    img.write(data0 * BLOCK, bytes((index * 19 + 7) & 0xFF for index in range(BLOCK)))
    img.write(data1 * BLOCK, bytes((index * 37 + 11) & 0xFF for index in range(BLOCK)))
    put32(block, 360 + extra, data0)
    put32(block, 360 + extra + 4, data1)
    block[2] |= 0x04
    put64(block, 16, 8192)
    put64(block, 24, 3)
    block[348:360] = b"\0" * 12
    set_node_footer(block, 4, 4, 0, NODE_COLD | NODE_FSYNC,
                    img.node_cp_version(), 0)
    refresh_inode_checksum(img, block)
    img.write(node * BLOCK, block)


def make_compact_checkpoint(image):
    img = F2fsImage(image)
    if img.cp_payload or img.cp_flags & (CP_ORPHAN | CP_COMPACT):
        raise RuntimeError("unsupported checkpoint for compact conversion")
    if img.cp_total != img.cp_start_sum + 7:
        raise RuntimeError("unexpected checkpoint pack layout")
    cp = bytearray(img.read(img.cp_start * BLOCK, BLOCK))
    base = img.cp_start + img.cp_start_sum
    summaries = [bytearray(img.read((base + index) * BLOCK, BLOCK))
                 for index in range(6)]
    compact = bytearray(BLOCK)
    compact[:F2FS_SUM_JOURNAL_SIZE] = \
        summaries[0][F2FS_SUM_JOURNAL_OFFSET:
                     F2FS_SUM_JOURNAL_OFFSET + F2FS_SUM_JOURNAL_SIZE]
    compact[F2FS_SUM_JOURNAL_SIZE:2 * F2FS_SUM_JOURNAL_SIZE] = \
        summaries[2][F2FS_SUM_JOURNAL_OFFSET:
                     F2FS_SUM_JOURNAL_OFFSET + F2FS_SUM_JOURNAL_SIZE]
    compact_blocks = []
    offset = 2 * F2FS_SUM_JOURNAL_SIZE
    for index in range(3):
        entries = 512 if cp[176 + index] else le16(cp, 116 + index * 2)
        if entries > 512:
            raise RuntimeError("invalid current data summary count")
        for slot in range(entries):
            if offset + F2FS_SUMMARY_SIZE > F2FS_SUM_TYPE:
                compact_blocks.append(compact)
                compact = bytearray(BLOCK)
                offset = 0
            compact[offset:offset + F2FS_SUMMARY_SIZE] = \
                summaries[index][slot * F2FS_SUMMARY_SIZE:
                                 (slot + 1) * F2FS_SUMMARY_SIZE]
            offset += F2FS_SUMMARY_SIZE
    compact_blocks.append(compact)
    data_sum_blocks = len(compact_blocks)
    total = 2 + 1 * 0 + data_sum_blocks + 3
    put32(cp, 132, le32(cp, 132) | CP_COMPACT)
    put32(cp, 136, total)
    put32(cp, 140, 1)
    offset = le32(cp, 164)
    crc = f2fs_crc32(F2FS_MAGIC, bytes(cp[:offset]))
    if offset < 4092:
        crc = f2fs_crc32(crc, bytes(cp[offset + 4:]))
    put32(cp, offset, crc)
    for index in range(2):
        target = img.cp_blkaddr + index * 512
        for block_index, content in enumerate(compact_blocks):
            img.write((target + 1 + block_index) * BLOCK, content)
        node_start = target + 1 + data_sum_blocks
        img.write(node_start * BLOCK, summaries[3])
        img.write((node_start + 1) * BLOCK, summaries[4])
        img.write((node_start + 2) * BLOCK, summaries[5])
        img.write(target * BLOCK, cp)
        img.write((target + total - 1) * BLOCK, cp)


def patch_bad_orphan(image):
    img = F2fsImage(image)
    if not img.cp_flags & CP_ORPHAN:
        raise RuntimeError("fixture checkpoint has no orphan list")
    block = img.cp_start + 1 + img.cp_payload
    raw = bytearray(img.read(block * BLOCK, BLOCK))
    put32(raw, 0, img.max_nid)
    img.write(block * BLOCK, raw)


def invalidate_new_checkpoint(image):
    img = F2fsImage(image)
    candidates = []
    for index in range(2):
        start = img.cp_blkaddr + index * 512
        first = img.read(start * BLOCK, BLOCK)
        if not checkpoint_crc(first):
            continue
        total = le32(first, 136)
        if total < 2 or total > 512:
            continue
        last_block = start + total - 1
        last = img.read(last_block * BLOCK, BLOCK)
        if not checkpoint_crc(last):
            continue
        candidates.append((le64(first, 0), last_block))
    if len(candidates) != 2:
        raise RuntimeError("expected two valid checkpoints before crash injection")
    _, last_block = max(candidates)
    img.write(last_block * BLOCK, bytes(BLOCK))


def make_dirty_checkpoint(image):
    img = F2fsImage(image)
    if img.cp_payload or img.cp_flags & CP_COMPACT:
        raise RuntimeError("dirty fixture expects a non-compact checkpoint without payload")
    for index in range(2):
        start = img.cp_blkaddr + index * 512
        first = bytearray(img.read(start * BLOCK, BLOCK))
        total = le32(first, 136)
        start_sum = le32(first, 140)
        if total - start_sum != 7:
            raise RuntimeError("unexpected checkpoint pack layout")
        put32(first, 132, le32(first, 132) & ~(CP_UMOUNT | 0x80 | 0x200 | CP_CRC_RECOVERY))
        put32(first, 136, total - 3)
        offset = le32(first, 164)
        crc = f2fs_crc32(F2FS_MAGIC, bytes(first[:offset]))
        if offset < 4092:
            crc = f2fs_crc32(crc, bytes(first[offset + 4:]))
        put32(first, offset, crc)
        img.write(start * BLOCK, first)
        img.write((start + total - 3 - 1) * BLOCK, first)


def cpio_newc(entries):
    output = bytearray()
    inode = 1

    def add(name, mode, data=b"", rdevmajor=0, rdevminor=0):
        nonlocal inode
        raw_name = name.encode() + b"\0"
        fields = (inode, mode, 0, 0, 2 if stat.S_ISDIR(mode) else 1, 0,
                  len(data), 0, 0, rdevmajor, rdevminor, len(raw_name), 0)
        output.extend(b"070701" + b"".join(f"{value:08x}".encode() for value in fields))
        output.extend(raw_name)
        output.extend(b"\0" * ((-(110 + len(raw_name))) % 4))
        output.extend(data)
        output.extend(b"\0" * ((-len(data)) % 4))
        inode += 1

    add(".", 0o040755)
    add("dev", 0o040755)
    add("proc", 0o040755)
    add("sys", 0o040755)
    add("mnt", 0o040755)
    add("dev/console", 0o020600, rdevmajor=5, rdevminor=1)
    for name, mode, data in entries:
        add(name, mode, data)
    add("TRAILER!!!", 0)
    return bytes(output)


def build_initramfs(build, work):
    compiler = os.environ.get("CC", "aarch64-linux-gnu-gcc")
    source = Path(__file__).with_name("f2fs-recovery-init.c")
    binary = work / "init"
    run([compiler, "-static", "-O2", "-Wall", "-Wextra", "-Werror",
         str(source), "-o", str(binary)])
    initramfs = work / "initramfs.cpio"
    initramfs.write_bytes(cpio_newc([("init", 0o100755, binary.read_bytes())]))
    return initramfs


def guest_log_name(work, label):
    return work / f"{label}.guest.log"


def run_guest(build, initramfs, image, mode, log):
    accel = os.environ.get("QEMU_ACCEL", "kvm")
    loglevel = os.environ.get("F2FS_RECOVERY_LOGLEVEL", "6")
    command = [os.environ.get("QEMU", "qemu-system-aarch64"),
               "-machine", "virt,virtualization=off", "-accel", accel,
               "-cpu", "host" if accel == "kvm" else "cortex-a72",
               "-m", "512", "-smp", "2", "-nographic", "-monitor", "none",
               "-no-reboot", "-nic", "none", "-kernel", str(build / "kernel.kern"),
               "-initrd", str(initramfs),
               "-drive", f"if=none,id=fixture,file={image},format=raw,cache=directsync",
               "-device", "virtio-blk-pci,drive=fixture",
               "-append", f"console=ttyAMA0 loglevel={loglevel} rdinit=/init panic=-1 "
               f"usb_gadget_functions=adb f2fs_recovery_mode={mode}"]
    try:
        output = run(command, log, timeout=240)
    except subprocess.TimeoutExpired as error:
        raise RuntimeError(f"QEMU timeout in {mode}, see {error}") from error
    if f"F2FS-RECOVERY-PASS: {mode}" not in output:
        tail = "\n".join(output.splitlines()[-20:])
        raise RuntimeError(f"guest did not verify {mode}, see {log}\n{tail}")
    return output


def test_fsync(build, initramfs, work, label, dirty):
    image = work / f"{label}.img"
    create_base_image(image, {"plain": bytes(8192)})
    if dirty:
        make_dirty_checkpoint(image)
    patch_fsync_inode(image)
    output = run_guest(build, initramfs, image, "fsync-dirty" if dirty else "fsync",
                       guest_log_name(work, label))
    fsck_output = fsck_clean(image, work / f"{label}.fsck.log")
    print(f"PASS {label}: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)
    del output


def test_fsync_cp(build, initramfs, work):
    image = work / "fsync-cp.img"
    create_base_image(image, {"plain": bytes(8192)})
    run_guest(build, initramfs, image, "write-marker",
              guest_log_name(work, "fsync-cp-write"))
    img = F2fsImage(image)
    if not img.cp_flags & CP_UMOUNT or not img.cp_flags & CP_CRC_RECOVERY:
        raise RuntimeError("writer checkpoint does not use CP_CRC_RECOVERY")
    patch_fsync_inode(image)
    run_guest(build, initramfs, image, "fsync", guest_log_name(work, "fsync-cp"))
    fsck_output = fsck_clean(image, work / "fsync-cp.fsck.log")
    print(f"PASS fsync-cp: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_dentry(build, initramfs, work):
    image = work / "dentry.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_new_inode(image)
    run_guest(build, initramfs, image, "dentry", guest_log_name(work, "dentry"))
    fsck_output = fsck_clean(image, work / "dentry.fsck.log")
    print(f"PASS dentry: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_truncate(build, initramfs, work):
    image = work / "truncate.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_truncate_inode(image)
    run_guest(build, initramfs, image, "truncate", guest_log_name(work, "truncate"))
    fsck_output = fsck_clean(image, work / "truncate.fsck.log")
    print(f"PASS truncate: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_dnode(build, initramfs, work):
    image = work / "dnode.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_dnode_inode(image)
    run_guest(build, initramfs, image, "dnode", guest_log_name(work, "dnode"))
    fsck_output = fsck_clean(image, work / "dnode.fsck.log")
    print(f"PASS dnode: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_xattr(build, initramfs, work):
    image = work / "xattr.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_xattr_inode(image)
    run_guest(build, initramfs, image, "mount-only", guest_log_name(work, "xattr"))
    fsck_output = fsck_clean(image, work / "xattr.fsck.log")
    img = F2fsImage(image)
    xnid = le32(img.read(img.nat_lookup(4)[2] * BLOCK, BLOCK), 76)
    if not xnid:
        raise RuntimeError("xattr node was not recovered")
    version, ino, block = img.nat_lookup(xnid)
    if ino != 4 or not block:
        raise RuntimeError("recovered xattr node is not owned by inode 4")
    raw = img.read(block * BLOCK, BLOCK)
    if le32(raw, 0) != 0xF2F52011 or raw[24] != 1 or le16(raw, 26) != 5:
        raise RuntimeError("recovered xattr header or entry mismatch")
    if raw[25] != 4 or raw[28:32] != b"test" or raw[32:37] != b"hello":
        raise RuntimeError("recovered xattr value mismatch")
    print(f"PASS xattr: node {xnid} recovered, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_rename(build, initramfs, work):
    image = work / "rename.img"
    create_base_image(image, {"plain": bytes(8192), "stale": bytes(4096)})
    before = F2fsImage(image)
    entries = root_entries(before)
    source = entries["plain"]
    victim = entries["stale"]
    patch_rename_inode(image)
    run_guest(build, initramfs, image, "rename", guest_log_name(work, "rename"))
    fsck_output = fsck_clean(image, work / "rename.fsck.log")
    after = F2fsImage(image)
    if root_entries(after).get("stale") != source:
        raise RuntimeError("stale dentry was not redirected to the source inode")
    if after.nat_lookup(victim)[2]:
        raise RuntimeError("victim inode was not removed")
    print(f"PASS rename: victim {victim} removed, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_dir(build, initramfs, work):
    image = work / "dir.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_dir_inode(image)
    run_guest(build, initramfs, image, "dir", guest_log_name(work, "dir"))
    fsck_output = fsck_clean(image, work / "dir.fsck.log")
    img = F2fsImage(image)
    if root_entries(img).get("newdir") != 5:
        raise RuntimeError("newdir dentry was not recovered")
    root_block = img.read(img.nat_lookup(img.root_ino)[2] * BLOCK, BLOCK)
    if le32(root_block, 12) != 3:
        raise RuntimeError("root link count was not updated for newdir")
    entry_block = img.read(img.nat_lookup(5)[2] * BLOCK, BLOCK)
    if le32(entry_block, 12) != 2:
        raise RuntimeError("newdir link count is wrong")
    print(f"PASS dir: newdir recovered, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_orphan(build, initramfs, work):
    image = work / "orphan.img"
    create_base_image(image, {"plain": bytes(8192)})
    run_guest(build, initramfs, image, "orphan-stage",
              guest_log_name(work, "orphan-stage"))
    staged = F2fsImage(image)
    if not staged.cp_flags & CP_ORPHAN:
        raise RuntimeError("unlink did not leave an orphan checkpoint")
    run_guest(build, initramfs, image, "orphan-check",
              guest_log_name(work, "orphan-check"))
    fsck_output = fsck_clean(image, work / "orphan.fsck.log")
    recovered = F2fsImage(image)
    if recovered.cp_flags & CP_ORPHAN:
        raise RuntimeError("recovery left the orphan flag set")
    print(f"PASS orphan: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_unmarked_dnode(build, initramfs, work):
    image = work / "unmarked-dnode.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_unmarked_dnode(image)
    run_guest(build, initramfs, image, "dnode",
              guest_log_name(work, "unmarked-dnode"))
    fsck_output = fsck_clean(image, work / "unmarked-dnode.fsck.log")
    print(f"PASS fsync-unmarked-dnode: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_unmarked_inode(build, initramfs, work):
    image = work / "unmarked-inode.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_unmarked_inode(image)
    run_guest(build, initramfs, image, "dnode",
              guest_log_name(work, "unmarked-inode"))
    fsck_output = fsck_clean(image, work / "unmarked-inode.fsck.log")
    print(f"PASS fsync-unmarked-inode: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_after_mark(build, initramfs, work):
    image = work / "after-mark.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_after_mark(image)
    run_guest(build, initramfs, image, "after-mark",
              guest_log_name(work, "after-mark"))
    fsck_output = fsck_clean(image, work / "after-mark.fsck.log")
    print(f"PASS fsync-after-mark: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_dind(build, initramfs, work):
    image = work / "dind.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_dind(image)
    run_guest(build, initramfs, image, "dind", guest_log_name(work, "dind"))
    fsck_output = fsck_clean(image, work / "dind.fsck.log")
    print(f"PASS dind: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_same_name(build, initramfs, work):
    image = work / "same-name.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_same_name(image)
    run_guest(build, initramfs, image, "same-name",
              guest_log_name(work, "same-name"))
    fsck_output = fsck_clean(image, work / "same-name.fsck.log")
    img = F2fsImage(image)
    if root_entries(img).get("same") != 6:
        raise RuntimeError("later same-name inode did not win")
    if img.nat_lookup(5)[2]:
        raise RuntimeError("replaced same-name inode was not removed")
    print(f"PASS same-name: later inode 6 won, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_old_version(build, initramfs, work):
    image = work / "old-version.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_fsync_inode(image)
    img = F2fsImage(image)
    start = img.main_blkaddr + img.cur_node_seg[1] * 512 + img.cur_node_off[1]
    raw = bytearray(img.read(start * BLOCK, BLOCK))
    put64(raw, 4084, (le64(raw, 4084) - 1) & 0xFFFFFFFFFFFFFFFF)
    img.write(start * BLOCK, raw)
    run_guest(build, initramfs, image, "mount-only",
              guest_log_name(work, "old-version"))
    fsck_output = fsck_clean(image, work / "old-version.fsck.log")
    print(f"PASS old-version: stale chain node ignored, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_chain_cycle(build, initramfs, work):
    image = work / "chain-cycle.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_cycle(image)
    log = guest_log_name(work, "chain-cycle")
    run_guest(build, initramfs, image, "expect-cycle", log)
    if "recovery failed stage=find_fsync r=117" not in log.read_text(errors="replace"):
        raise RuntimeError(f"looped chain was not rejected at find_fsync, see {log}")
    print("PASS chain-cycle: looped chain rejected with EUCLEAN", flush=True)


def test_bad_orphan(build, initramfs, work):
    image = work / "bad-orphan.img"
    create_base_image(image, {"plain": bytes(8192)})
    run_guest(build, initramfs, image, "orphan-stage",
              guest_log_name(work, "bad-orphan-stage"))
    patch_bad_orphan(image)
    log = guest_log_name(work, "bad-orphan")
    run_guest(build, initramfs, image, "expect-bad-orphan", log)
    if "recovery failed stage=load_orphans r=117" not in log.read_text(errors="replace"):
        raise RuntimeError(f"bad orphan was not rejected at load_orphans, see {log}")
    print("PASS bad-orphan: malformed orphan list rejected with EUCLEAN", flush=True)


def test_ro(build, initramfs, work):
    image = work / "ro.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_fsync_inode(image)
    with image.open("rb") as stream:
        before = hashlib.file_digest(stream, "sha256").hexdigest()
    run_guest(build, initramfs, image, "ro", guest_log_name(work, "ro"))
    with image.open("rb") as stream:
        after = hashlib.file_digest(stream, "sha256").hexdigest()
    if before != after:
        raise RuntimeError("read-only mount modified the image")
    fsck_output = fsck_clean(image, work / "ro.fsck.log")
    print(f"PASS ro: read-only mount left image unchanged, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_crash_recovery(build, initramfs, work):
    image = work / "crash-recovery.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_fsync_inode(image)
    run_guest(build, initramfs, image, "fsync",
              guest_log_name(work, "crash-first"))
    invalidate_new_checkpoint(image)
    run_guest(build, initramfs, image, "fsync",
              guest_log_name(work, "crash-second"))
    fsck_output = fsck_clean(image, work / "crash-recovery.fsck.log")
    print(f"PASS crash-recovery: replay after torn checkpoint commit, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_compact(build, initramfs, work):
    image = work / "compact.img"
    create_base_image(image, {"plain": bytes(8192)})
    make_compact_checkpoint(image)
    compact = F2fsImage(image)
    if not compact.cp_flags & CP_COMPACT:
        raise RuntimeError("compact checkpoint flag is missing")
    patch_fsync_inode(image)
    run_guest(build, initramfs, image, "fsync", guest_log_name(work, "compact"))
    fsck_output = fsck_clean(image, work / "compact.fsck.log")
    print(f"PASS compact: compact summary recovery, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_encrypted(build, initramfs, work):
    image = work / "encrypted.img"
    create_base_image(image, {"plain": bytes(8192)})
    old_blocks = inode_data_blocks(image)
    patch_encrypted_fsync(image)
    run_guest(build, initramfs, image, "encrypted",
              guest_log_name(work, "encrypted"))
    fsck_output = fsck_clean(image, work / "encrypted.fsck.log")
    img = F2fsImage(image)
    _, ino, block = img.nat_lookup(4)
    if ino != 4 or not block:
        raise RuntimeError("encrypted fixture inode is missing")
    raw = img.read(block * BLOCK, BLOCK)
    if not raw[2] & 0x04:
        raise RuntimeError("recovered inode lost the encryption flag")
    extra, _, _ = inode_layout(raw)
    blocks = [le32(raw, 360 + extra), le32(raw, 360 + extra + 4)]
    for addr, (multiplier, addend) in zip(blocks, ((19, 7), (37, 11))):
        if addr < img.main_blkaddr or addr >= img.block_count:
            raise RuntimeError("encrypted fixture data block is not allocated")
        pattern = bytes((index * multiplier + addend) & 0xFF
                        for index in range(BLOCK))
        if img.read(addr * BLOCK, BLOCK) != pattern:
            raise RuntimeError("encrypted raw data was not relocated verbatim")
    if old_blocks and blocks == old_blocks:
        raise RuntimeError("encrypted data blocks were not relocated")
    print(f"PASS encrypted: raw relocation without key, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--only", choices=("fsync", "fsync-dirty", "dentry",
                                           "truncate", "dnode", "xattr", "rename",
                                           "fsync-cp", "dir", "orphan",
                                           "fsync-unmarked-dnode",
                                           "fsync-unmarked-inode",
                                           "fsync-after-mark", "dind", "same-name",
                                           "old-version", "chain-cycle", "bad-orphan",
                                           "ro", "crash-recovery", "compact",
                                           "encrypted"),
                        action="append")
    args = parser.parse_args()
    build = args.build.resolve()
    if not (build / "kernel.kern").is_file():
        raise RuntimeError(f"missing {build / 'kernel.kern'}")
    args.work.mkdir(parents=True, exist_ok=False)
    initramfs = build_initramfs(build, args.work)
    cases = args.only or ["fsync", "fsync-dirty", "dentry", "truncate", "dnode",
                          "xattr", "rename", "fsync-cp", "dir", "orphan",
                          "fsync-unmarked-dnode", "fsync-unmarked-inode",
                          "fsync-after-mark", "dind", "same-name", "old-version",
                          "chain-cycle", "bad-orphan", "ro", "crash-recovery",
                          "compact", "encrypted"]
    for case in cases:
        if case == "fsync":
            test_fsync(build, initramfs, args.work, case, False)
        elif case == "fsync-dirty":
            test_fsync(build, initramfs, args.work, case, True)
        elif case == "dentry":
            test_dentry(build, initramfs, args.work)
        elif case == "truncate":
            test_truncate(build, initramfs, args.work)
        elif case == "dnode":
            test_dnode(build, initramfs, args.work)
        elif case == "xattr":
            test_xattr(build, initramfs, args.work)
        elif case == "rename":
            test_rename(build, initramfs, args.work)
        elif case == "fsync-cp":
            test_fsync_cp(build, initramfs, args.work)
        elif case == "dir":
            test_dir(build, initramfs, args.work)
        elif case == "orphan":
            test_orphan(build, initramfs, args.work)
        elif case == "fsync-unmarked-dnode":
            test_unmarked_dnode(build, initramfs, args.work)
        elif case == "fsync-unmarked-inode":
            test_unmarked_inode(build, initramfs, args.work)
        elif case == "fsync-after-mark":
            test_after_mark(build, initramfs, args.work)
        elif case == "dind":
            test_dind(build, initramfs, args.work)
        elif case == "same-name":
            test_same_name(build, initramfs, args.work)
        elif case == "old-version":
            test_old_version(build, initramfs, args.work)
        elif case == "chain-cycle":
            test_chain_cycle(build, initramfs, args.work)
        elif case == "bad-orphan":
            test_bad_orphan(build, initramfs, args.work)
        elif case == "ro":
            test_ro(build, initramfs, args.work)
        elif case == "crash-recovery":
            test_crash_recovery(build, initramfs, args.work)
        elif case == "compact":
            test_compact(build, initramfs, args.work)
        elif case == "encrypted":
            test_encrypted(build, initramfs, args.work)
    print(f"F2FS-RECOVERY: {len(cases)} passed, 0 failed")


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"f2fs-recovery: {error}", file=sys.stderr)
        raise SystemExit(1)

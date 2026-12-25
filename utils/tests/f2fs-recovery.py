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
F2FS_SUPER_OFFSET = 1024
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


def create_base_image(image, files, directories=(), image_size=96 << 20,
                      extra_features=""):
    tree = image.with_suffix(".tree")
    tree.mkdir()
    for name in directories:
        (tree / name).mkdir(parents=True, exist_ok=True)
    for name, content in files.items():
        path = tree / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)
    with image.open("xb") as stream:
        stream.truncate(image_size)
    features = "extra_attr,inode_checksum,flexible_inline_xattr"
    if extra_features:
        features = f"{features},{extra_features}"
    run(["mkfs.f2fs", "-q", "-f", "-U", UUID, "-O", features, image])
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


def patch_fsync_rounds(image):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    template = img.read(inode_block * BLOCK, BLOCK)
    extra, _, _ = inode_layout(template)
    new_ino = first_free_nid(img)
    node0, node1 = warm_node_blocks(img, 2)
    data0, data1 = warm_data_blocks(img, 2)
    pattern0 = bytes((index * 19 + 7) & 0xFF for index in range(BLOCK))
    pattern1 = bytes((index * 37 + 11) & 0xFF for index in range(BLOCK))
    img.write(data0 * BLOCK, pattern0)
    img.write(data1 * BLOCK, pattern1)
    first = new_inode_page(img, template, new_ino, data0, b"round1",
                           img.node_cp_version(), node1)
    second = bytearray(first)
    put32(second, 88, len(b"round2"))
    second[92:92 + 255] = b"\0" * 255
    second[92:92 + len(b"round2")] = b"round2"
    put32(second, 360 + extra + 4, data1)
    put64(second, 16, 2 * BLOCK)
    put64(second, 24, 3)
    second[348:360] = b"\0" * 12
    set_node_footer(second, new_ino, new_ino, 0,
                    NODE_COLD | NODE_FSYNC | NODE_DENT,
                    img.node_cp_version(), 0)
    refresh_inode_checksum(img, second)
    img.write(node0 * BLOCK, first)
    img.write(node1 * BLOCK, second)


def patch_reserved_inode(image):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    extra, _, _ = inode_layout(inode)
    data = warm_data_blocks(img, 1)[0]
    node = warm_node_blocks(img, 1)[0]
    img.write(data * BLOCK, bytes((index * 19 + 7) & 0xFF for index in range(BLOCK)))
    put32(inode, 360 + extra, data)
    put32(inode, 360 + extra + 4, 0xFFFFFFFF)
    put64(inode, 16, 2 * BLOCK)
    put64(inode, 24, 3)
    inode[348:360] = b"\0" * 12
    set_node_footer(inode, 4, 4, 0, NODE_COLD | NODE_FSYNC,
                    img.node_cp_version(), 0)
    refresh_inode_checksum(img, inode)
    img.write(node * BLOCK, inode)


def patch_reserved_replay(image, materialize):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    extra, _, _ = inode_layout(inode)
    node = warm_node_blocks(img, 1)[0]
    if materialize:
        data = warm_data_blocks(img, 1)[0]
        img.write(data * BLOCK,
                  bytes((index * 47 + 13) & 0xFF for index in range(BLOCK)))
    else:
        data = 0
    put32(inode, 360 + extra + 4, data)
    put64(inode, 16, 8192)
    inode[348:360] = b"\0" * 12
    set_node_footer(inode, ino, ino, 0, NODE_COLD | NODE_FSYNC,
                    img.node_cp_version(), 0)
    refresh_inode_checksum(img, inode)
    img.write(node * BLOCK, inode)


def patch_free_nat_entry(image, nid, previous_ino, version):
    img = F2fsImage(image)
    block_offset = nid // 455
    address = img.nat_blkaddr + (block_offset << 1) - (block_offset & 511)
    if bit_test(img.nat_bitmap, block_offset):
        address += 512
    raw = bytearray(img.read(address * BLOCK, BLOCK))
    offset = (nid % 455) * 9
    raw[offset] = version
    put32(raw, offset + 1, previous_ino)
    put32(raw, offset + 5, 0)
    img.write(address * BLOCK, raw)


def patch_dnode_only(image, inode_first=False, keep_size=False):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    node_blocks = warm_node_blocks(img, 2 if inode_first else 1)
    dnode_block = node_blocks[-1]
    data = warm_data_blocks(img, 1)[0]
    img.write(data * BLOCK, bytes((index * 43 + 17) & 0xFF for index in range(BLOCK)))
    dnode = bytearray(BLOCK)
    put32(dnode, 0, data)
    set_node_footer(dnode, first_free_nid(img), ino, 1,
                    NODE_COLD | NODE_FSYNC, img.node_cp_version(), 0)
    img.write(dnode_block * BLOCK, dnode)
    if inode_first:
        put64(inode, 16, 8192)
        put64(inode, 24, 3)
        inode[348:360] = b"\0" * 12
        if keep_size:
            inode[2] |= 0x10
        set_node_footer(inode, ino, ino, 0, NODE_COLD | NODE_FSYNC,
                        img.node_cp_version(), dnode_block)
        refresh_inode_checksum(img, inode)
        img.write(node_blocks[0] * BLOCK, inode)


def patch_xattr_only(image):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain inode is missing")
    inode = img.read(inode_block * BLOCK, BLOCK)
    xnid = le32(inode, 76)
    _, xino, xblock = img.nat_lookup(xnid)
    if not xnid or xino != ino or not xblock:
        raise RuntimeError("committed external xattr node is missing")
    xattr = bytearray(img.read(xblock * BLOCK, BLOCK))
    if xattr[28:32] != b"test" or le16(xattr, 26) != 5:
        raise RuntimeError("expected external user.test xattr")
    xattr[32:37] = b"world"
    log_node = warm_node_blocks(img, 1)[0]
    set_node_footer(xattr, xnid, ino, 0x1FFFFFFF,
                    NODE_COLD | NODE_FSYNC, img.node_cp_version(), 0)
    img.write(log_node * BLOCK, xattr)


def patch_inode_xattr_allocation_order(image):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain inode is missing")
    template = img.read(inode_block * BLOCK, BLOCK)
    cursor=max(le32(img.cp_block,152),img.root_ino+1)
    if cursor>=64:
        raise RuntimeError("fixture allocation cursor is outside the low-NID range")
    first_ino=first_free_nid(img,cursor)
    checkpoint=bytearray(img.cp_block)
    put32(checkpoint,152,first_ino)
    checksum_offset=le32(checkpoint,164)
    checksum=f2fs_crc32(F2FS_MAGIC,checkpoint[:checksum_offset])
    if checksum_offset<4092:
        checksum=f2fs_crc32(checksum,checkpoint[checksum_offset+4:])
    put32(checkpoint,checksum_offset,checksum)
    img.write(img.cp_start*BLOCK,checkpoint)
    img.write((img.cp_start+img.cp_total-1)*BLOCK,checkpoint)
    img=F2fsImage(image)
    if le32(img.cp_block,152)!=first_ino:
        raise RuntimeError("fixture did not publish inode A as the NID cursor")
    second_ino=first_free_nid(img,first_ino+1)
    xattr_nid=first_free_nid(img,second_ino+1)
    for nid in (first_ino,second_ino,xattr_nid):
        if img.nat_lookup(nid)[2]:
            raise RuntimeError(f"fixture NID {nid} is occupied")
    node_a,node_b,node_xattr=warm_node_blocks(img,3)
    data_a,data_b=warm_data_blocks(img,2)
    img.write(data_a*BLOCK,bytes((index*73+19)&0xFF for index in range(BLOCK)))
    img.write(data_b*BLOCK,bytes((index*47+13)&0xFF for index in range(BLOCK)))
    version=img.node_cp_version()
    page_a=new_inode_page(img,template,first_ino,data_a,b"freshA",version,node_b)
    page_b=new_inode_page(img,template,second_ino,data_b,b"freshB",version,node_xattr)
    put32(page_b,76,xattr_nid)
    put64(page_b,24,3)
    # As in patch_xattr_inode: the list starts in the node, with no inline room.
    page_b[3]&=~1
    put16(page_b,362,0)
    refresh_inode_checksum(img,page_b)
    xattr=bytearray(BLOCK)
    put32(xattr,0,0xF2F52011)
    put32(xattr,4,1)
    xattr[24]=1
    xattr[25]=4
    put16(xattr,26,5)
    xattr[28:32]=b"test"
    xattr[32:37]=b"hello"
    set_node_footer(xattr,xattr_nid,second_ino,0x1FFFFFFF,
                    NODE_COLD|NODE_FSYNC,version,0)
    img.write(node_a*BLOCK,page_a)
    img.write(node_b*BLOCK,page_b)
    img.write(node_xattr*BLOCK,xattr)
    return first_ino,second_ino,xattr_nid


def patch_two_victim_replacements(image):
    img=F2fsImage(image)
    entries=root_entries(img)
    first_ino=entries.get("plain",0)
    second_ino=entries.get("second",0)
    victim=entries.get("stale",0)
    if not first_ino or not second_ino or not victim or entries.get("alias")!=victim:
        raise RuntimeError("two-link victim fixture is incomplete")
    nodes=warm_node_blocks(img,2)
    pages=[]
    for ino,name,next_block in ((first_ino,b"stale",nodes[1]),
                                (second_ino,b"alias",0)):
        _,owner,block=img.nat_lookup(ino)
        if owner!=ino or not block:
            raise RuntimeError("replacement source inode is missing")
        raw=bytearray(img.read(block*BLOCK,BLOCK))
        put32(raw,12,2)
        put32(raw,84,img.root_ino)
        put32(raw,88,len(name))
        raw[92:347]=bytes(255)
        raw[92:92+len(name)]=name
        raw[348:360]=bytes(12)
        set_node_footer(raw,ino,ino,0,NODE_COLD|NODE_FSYNC|NODE_DENT,
                        img.node_cp_version(),next_block)
        refresh_inode_checksum(img,raw)
        pages.append(raw)
    img.write(nodes[0]*BLOCK,pages[0])
    img.write(nodes[1]*BLOCK,pages[1])


def patch_many_reserved_dnodes(image):
    img = F2fsImage(image)
    ino = root_entries(img).get("plain", 0)
    _, nat_ino, inode_block = img.nat_lookup(ino)
    if not ino or nat_ino != ino or not inode_block:
        raise RuntimeError("seed plain inode is missing")
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    extra, _, direct = inode_layout(inode)
    noffsets = (1, 2, 4, 5, 6, 7)
    nodes = warm_node_blocks(img, len(noffsets) + 1)
    nids = []
    for nid in range(first_free_nid(img), img.max_nid):
        _, owner, block = img.nat_lookup(nid)
        if not owner and not block:
            nids.append(nid)
            if len(nids) == len(noffsets):
                break
    if len(nids) != len(noffsets):
        raise RuntimeError("not enough free dnode nids")
    for index, noffset in enumerate(noffsets):
        raw = bytearray(BLOCK)
        for slot in range(1018):
            put32(raw, slot * 4, 0xFFFFFFFF)
        next_block = nodes[index + 2] if index + 1 < len(noffsets) else 0
        set_node_footer(raw, nids[index], ino, noffset,
                        NODE_COLD | NODE_FSYNC, img.node_cp_version(), next_block)
        img.write(nodes[index + 1] * BLOCK, raw)
    maximum = direct + len(noffsets) * 1018
    put64(inode, 16, maximum * BLOCK)
    inode[348:360] = b"\0" * 12
    set_node_footer(inode, ino, ino, 0, NODE_COLD | NODE_FSYNC,
                    img.node_cp_version(), nodes[1])
    refresh_inode_checksum(img, inode)
    img.write(nodes[0] * BLOCK, inode)


def patch_unmarked_dent(image):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    template = img.read(inode_block * BLOCK, BLOCK)
    data = warm_data_blocks(img, 1)[0]
    node0, node1 = warm_node_blocks(img, 2)
    img.write(data * BLOCK, bytes((index * 73 + 19) & 0xFF for index in range(BLOCK)))
    first = new_inode_page(img, template, 5, data, b"fresh", img.node_cp_version(), node1)
    set_node_footer(first, 5, 5, 0, NODE_COLD | NODE_DENT, img.node_cp_version(), node1)
    second = bytearray(first)
    set_node_footer(second, 5, 5, 0, NODE_COLD | NODE_FSYNC, img.node_cp_version(), 0)
    refresh_inode_checksum(img, first)
    refresh_inode_checksum(img, second)
    img.write(node0 * BLOCK, first)
    img.write(node1 * BLOCK, second)


def patch_bad_crc(image):
    img = F2fsImage(image)
    if not img.cp_flags & CP_CRC_RECOVERY:
        raise RuntimeError("CRC fixture requires CP_CRC_RECOVERY")
    patch_fsync_inode(image)
    img = F2fsImage(image)
    block = img.main_blkaddr + img.cur_node_seg[1] * 512 + img.cur_node_off[1]
    raw = bytearray(img.read(block * BLOCK, BLOCK))
    cpver = le64(raw, 4084)
    put64(raw, 4084, ((cpver >> 32 ^ 1) << 32) | (cpver & 0xFFFFFFFF))
    refresh_inode_checksum(img, raw)
    img.write(block * BLOCK, raw)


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


def patch_dnode_extension(image, inode_first=False, keep_size=False):
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    node_blocks = warm_node_blocks(img, 2 if inode_first else 1)
    dnode_block = node_blocks[-1]
    data = warm_data_blocks(img, 1)[0]
    img.write(data * BLOCK, bytes((index * 43 + 17) & 0xFF for index in range(BLOCK)))
    dnode = bytearray(BLOCK)
    put32(dnode, 0, data)
    set_node_footer(dnode, first_free_nid(img), ino, 1,
                    NODE_COLD | NODE_FSYNC, img.node_cp_version(), 0)
    img.write(dnode_block * BLOCK, dnode)
    if inode_first:
        put64(inode, 16, 8192)
        put64(inode, 24, 3)
        inode[348:360] = b"\0" * 12
        if keep_size:
            inode[2] |= 0x10
        set_node_footer(inode, ino, ino, 0, NODE_COLD | NODE_FSYNC,
                        img.node_cp_version(), dnode_block)
        refresh_inode_checksum(img, inode)
        img.write(node_blocks[0] * BLOCK, inode)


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
    # The list above starts in the node, so the inode has no inline room for one:
    # with INLINE_XATTR its header would have to be in the inode. The committed
    # inode, which holds no attribute, gets the same layout as the logged one.
    block[3] &= ~1
    put16(block, 362, 0)
    if img.feature & 0x20:
        refresh_inode_checksum(img, block)
    img.write(inode_block * BLOCK, block)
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


def patch_new_inode(image, name=b"fresh", new_ino=None, links=1):
    img = F2fsImage(image)
    version, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    template = img.read(inode_block * BLOCK, BLOCK)
    extra, xattrs, direct = inode_layout(template)
    if new_ino is None:
        new_ino = first_free_nid(img)
    if img.nat_lookup(new_ino)[2]:
        raise RuntimeError(f"inode {new_ino} is already allocated")
    data = img.next_free_block(img.cur_data_seg[1], img.cur_data_off[1])
    node = img.next_free_block(img.cur_node_seg[1], img.cur_node_off[1])
    img.write(data * BLOCK, bytes((index * 73 + 19) & 0xFF for index in range(BLOCK)))
    block = bytearray(BLOCK)
    put16(block, 0, 0o100644)
    block[2] = 0
    block[3] = template[3]
    put32(block, 4, 0)
    put32(block, 8, 0)
    put32(block, 12, links)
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


def patch_main_end_chain(image):
    img = F2fsImage(image)
    main_end = img.main_blkaddr + img.segment_count_main * 512
    segment_end = le32(img.superblock, 72) + le32(img.superblock, 48) * 512
    disk_blocks = img.path.stat().st_size // BLOCK
    block_count = img.block_count
    if block_count <= main_end:
        block_count = max(main_end + 128, segment_end)
    if block_count > disk_blocks or block_count <= main_end:
        raise RuntimeError("fixture image has no space beyond the main area")
    for copy in range(2):
        start = copy * 512 * BLOCK + F2FS_SUPER_OFFSET
        raw = bytearray(img.read(start, 3072))
        put64(raw, 36, block_count)
        img.write(start, raw)
    img = F2fsImage(image)
    inode_block = img.main_blkaddr + img.cur_node_seg[1] * 512 + img.cur_node_off[1]
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    set_node_footer(inode, 4, 4, 0, NODE_COLD | NODE_FSYNC,
                    img.node_cp_version(), main_end)
    refresh_inode_checksum(img, inode)
    img.write(inode_block * BLOCK, inode)
    tail = bytearray(BLOCK)
    put64(tail, 4084, img.node_cp_version())
    img.write(main_end * BLOCK, tail)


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


def run_guest(build, initramfs, image, mode, log, mount_options=None):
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
               f"usb_gadget_functions=adb f2fs_recovery_mode={mode} "
               f"f2fs_recovery_options={mount_options or ''}"]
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


def test_fsync_rounds(build, initramfs, work):
    image = work / "fsync-rounds.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_fsync_rounds(image)
    run_guest(build, initramfs, image, "fsync-rounds",
              guest_log_name(work, "fsync-rounds"))
    fsck_output = fsck_clean(image, work / "fsync-rounds.fsck.log")
    img = F2fsImage(image)
    entries = root_entries(img)
    if "round1" in entries or entries.get("round2") != 5:
        raise RuntimeError("recovery did not keep only the last fsync dentry")
    print(f"PASS fsync-rounds: two fsync versions replayed, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_bad_crc(build, initramfs, work):
    image = work / "bad-crc.img"
    create_base_image(image, {"plain": bytes(8192)})
    run_guest(build, initramfs, image, "write-marker",
              guest_log_name(work, "bad-crc-checkpoint"))
    patch_bad_crc(image)
    run_guest(build, initramfs, image, "mount-only",
              guest_log_name(work, "bad-crc"))
    fsck_output = fsck_clean(image, work / "bad-crc.fsck.log")
    print(f"PASS bad-crc: same low version with stale CRC ignored, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_reserved_new_addr(build, initramfs, work):
    image = work / "reserved-new-addr.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_reserved_inode(image)
    run_guest(build, initramfs, image, "reserve-hole",
              guest_log_name(work, "reserved-new-addr"))
    fsck_output = fsck_clean(image, work / "reserved-new-addr.fsck.log")
    img = F2fsImage(image)
    inode = img.read(img.nat_lookup(4)[2] * BLOCK, BLOCK)
    extra, _, _ = inode_layout(inode)
    if le32(inode, 360 + extra + 4) != 0xFFFFFFFF:
        raise RuntimeError("reserved address was replaced by a physical block")
    print(f"PASS reserved-new-addr: reservation remains a hole, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_reserved_write(build, initramfs, work):
    image = work / "reserved-write.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_reserved_inode(image)
    run_guest(build, initramfs, image, "reserve-write",
              guest_log_name(work, "reserved-write"))
    fsck_output = fsck_clean(image, work / "reserved-write.fsck.log")
    print(f"PASS reserved-write: partial overwrite consumed reservation, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_reserved_truncate(build, initramfs, work):
    image = work / "reserved-truncate.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_reserved_inode(image)
    run_guest(build, initramfs, image, "reserve-truncate",
              guest_log_name(work, "reserved-truncate"))
    fsck_output = fsck_clean(image, work / "reserved-truncate.fsck.log")
    print(f"PASS reserved-truncate: punch consumed reservation, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_reserved_replay(build, initramfs, work, materialize):
    label = "reserved-replay-data" if materialize else "reserved-replay-null"
    image = work / f"{label}.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_reserved_inode(image)
    run_guest(build, initramfs, image, "reserve-hole",
              guest_log_name(work, f"{label}-initial"))
    patch_reserved_replay(image, materialize)
    mode = "reserve-replay" if materialize else "reserve-replay-hole"
    run_guest(build, initramfs, image, mode, guest_log_name(work, label))
    fsck_output = fsck_clean(image, work / f"{label}.fsck.log")
    print(f"PASS {label}: replay replaced reserved slot, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_orphan_reserved_retry(build, initramfs, work):
    image = work / "orphan-reserved-retry.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_reserved_inode(image)
    run_guest(build, initramfs, image, "orphan-reserve-stage",
              guest_log_name(work, "orphan-reserve-stage"))
    orphaned = F2fsImage(image)
    if not orphaned.cp_flags & CP_ORPHAN:
        raise RuntimeError("reserved orphan checkpoint flag was not published")
    _, ino, inode_block = orphaned.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("reserved orphan inode missing from NAT")
    inode = orphaned.read(inode_block * BLOCK, BLOCK)
    extra, _, _ = inode_layout(inode)
    if le32(inode, 360 + extra + 4) != 0xFFFFFFFF:
        raise RuntimeError("orphan fixture has no NEW_ADDR slot")
    orphan_valid = le64(orphaned.cp_block, 16)
    expected_valid = orphan_valid - 3
    run_guest(build, initramfs, image, "orphan-reserve-check",
              guest_log_name(work, "orphan-reserve-first"))
    first = F2fsImage(image)
    first_valid = le64(first.cp_block, 16)
    if first.cp_flags & CP_ORPHAN:
        raise RuntimeError("first recovery left the orphan checkpoint flag set")
    invalidate_new_checkpoint(image)
    retry = F2fsImage(image)
    if not retry.cp_flags & CP_ORPHAN or le64(retry.cp_block, 16) != orphan_valid:
        raise RuntimeError("interrupted recovery did not restore the old orphan checkpoint")
    run_guest(build, initramfs, image, "orphan-reserve-check",
              guest_log_name(work, "orphan-reserve-retry"))
    recovered = F2fsImage(image)
    recovered_valid = le64(recovered.cp_block, 16)
    if recovered.cp_flags & CP_ORPHAN:
        raise RuntimeError("retry left the orphan checkpoint flag set")
    if first_valid != expected_valid or recovered_valid != expected_valid:
        raise RuntimeError("orphan reservation valid-block accounting mismatch")
    fsck_output = fsck_clean(image, work / "orphan-reserved-retry.fsck.log")
    print(f"PASS orphan-reserved-retry: valid blocks {orphan_valid}->{recovered_valid} "
          f"after interrupted retry, fsck clean ({fsck_output.count('[Ok..]')} Ok checks)",
          flush=True)


def test_unmarked_dent(build, initramfs, work):
    image = work / "unmarked-dent.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_unmarked_dent(image)
    run_guest(build, initramfs, image, "no-fresh",
              guest_log_name(work, "unmarked-dent"))
    fsck_output = fsck_clean(image, work / "unmarked-dent.fsck.log")
    print(f"PASS unmarked-dent: unmarked dentry ignored, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_dentry(build, initramfs, work):
    image = work / "dentry.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_new_inode(image)
    run_guest(build, initramfs, image, "dentry", guest_log_name(work, "dentry"))
    fsck_output = fsck_clean(image, work / "dentry.fsck.log")
    print(f"PASS dentry: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_recovered_link_count(build, initramfs, work):
    image = work / "recovered-link-count.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_new_inode(image, b"fresh", links=2)
    run_guest(build, initramfs, image, "dentry",
              guest_log_name(work, "recovered-link-count"))
    fsck_output = fsck_clean(image, work / "recovered-link-count.fsck.log")
    img = F2fsImage(image)
    _, ino, block = img.nat_lookup(5)
    if ino != 5 or not block or le32(img.read(block * BLOCK, BLOCK), 12) != 1:
        raise RuntimeError("recovered inode link count does not match restored name")
    print(f"PASS recovered-link-count: one restored dentry has one link, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_reused_free_nat(build, initramfs, work):
    image=work/"reused-free-nat.img"
    create_base_image(image,{"plain":bytes(8192)})
    patch_free_nat_entry(image,5,4,9)
    patch_new_inode(image,b"fresh",new_ino=5)
    run_guest(build,initramfs,image,"dentry",guest_log_name(work,"reused-free-nat"))
    fsck_output=fsck_clean(image,work/"reused-free-nat.fsck.log")
    img=F2fsImage(image)
    version,ino,block=img.nat_lookup(5)
    if (version,ino)!=(9,5) or not block:
        raise RuntimeError("recovered free NAT entry did not preserve version and owner")
    print(f"PASS reused-free-nat: version {version}, inode {ino}, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)",flush=True)


def test_inode_xattr_allocation_order(build,initramfs,work):
    image=work/"inode-xattr-order.img"
    create_base_image(image,{"plain":bytes(8192)})
    first_ino,second_ino,xattr_nid=patch_inode_xattr_allocation_order(image)
    run_guest(build,initramfs,image,"multi-inode-xattr",
              guest_log_name(work,"inode-xattr-order"))
    fsck_output=fsck_clean(image,work/"inode-xattr-order.fsck.log")
    img=F2fsImage(image)
    _,owner,inode_block=img.nat_lookup(second_ino)
    if owner!=second_ino or not inode_block:
        raise RuntimeError("second recovered inode is missing")
    entries=root_entries(img)
    if entries.get("freshA")!=first_ino or entries.get("freshB")!=second_ino:
        raise RuntimeError("recovered inode names have the wrong NIDs")
    inode=img.read(inode_block*BLOCK,BLOCK)
    xnid=le32(inode,76)
    _,owner,xblock=img.nat_lookup(xnid)
    if xnid!=xattr_nid or owner!=second_ino or not xblock:
        raise RuntimeError("auxiliary xattr node stole a fixed inode NID")
    raw=img.read(xblock*BLOCK,BLOCK)
    if raw[28:32]!=b"test" or raw[32:37]!=b"hello":
        raise RuntimeError("second recovered inode lost external xattr")
    print(f"PASS inode-xattr-allocation-order: IDs {first_ino}/{second_ino} retained, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)",flush=True)


def test_xattr_only(build,initramfs,work):
    image=work/"xattr-only.img"
    create_base_image(image,{"plain":bytes(8192)})
    patch_xattr_inode(image)
    run_guest(build,initramfs,image,"mount-only",
              guest_log_name(work,"xattr-only-initial"))
    patch_xattr_only(image)
    run_guest(build,initramfs,image,"mount-only",
              guest_log_name(work,"xattr-only"))
    fsck_output=fsck_clean(image,work/"xattr-only.fsck.log")
    img=F2fsImage(image)
    inode=img.read(img.nat_lookup(4)[2]*BLOCK,BLOCK)
    xnid=le32(inode,76)
    _,owner,xblock=img.nat_lookup(xnid)
    raw=img.read(xblock*BLOCK,BLOCK)
    if owner!=4 or raw[28:32]!=b"test" or raw[32:37]!=b"world":
        raise RuntimeError("xattr-only fsync node was not replayed")
    print(f"PASS xattr-only: existing external xattr updated, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)",flush=True)


def test_two_victim_replacements(build,initramfs,work):
    image=work/"two-victim-replacements.img"
    create_base_image(image,{"plain":bytes(8192),"stale":bytes(4096),
                             "second":bytes(4096)})
    run_guest(build,initramfs,image,"link-stage",
              guest_log_name(work,"two-victim-link-stage"))
    victim=root_entries(F2fsImage(image))["stale"]
    patch_two_victim_replacements(image)
    run_guest(build,initramfs,image,"two-replacements",
              guest_log_name(work,"two-victim-replacements"))
    fsck_output=fsck_clean(image,work/"two-victim-replacements.fsck.log")
    img=F2fsImage(image)
    entries=root_entries(img)
    if entries.get("stale")!=entries.get("plain") or \
            entries.get("alias")!=entries.get("second") or img.nat_lookup(victim)[2]:
        raise RuntimeError("two replacements did not remove the last victim link")
    print(f"PASS two-victim-replacements: last link removed, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)",flush=True)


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


def test_dnode_extension(build, initramfs, work, label, inode_first, keep_size=False):
    image = work / f"{label}.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_dnode_extension(image, inode_first=inode_first, keep_size=keep_size)
    mode = "dnode-keep" if keep_size else "dnode"
    run_guest(build, initramfs, image, mode, guest_log_name(work, label))
    fsck_output = fsck_clean(image, work / f"{label}.fsck.log")
    print(f"PASS {label}: guest verified, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_main_end_chain(build, initramfs, work):
    image=work/"main-end-chain.img"
    create_base_image(image,{"plain":bytes(8192)},image_size=97<<20)
    patch_fsync_inode(image)
    patch_main_end_chain(image)
    run_guest(build,initramfs,image,"fsync",guest_log_name(work,"main-end-chain"))
    fsck_output=fsck_clean(image,work/"main-end-chain.fsck.log")
    print(f"PASS main-end-chain: ignored next block at main_end, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)",flush=True)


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


def test_rename_links(build, initramfs, work):
    image = work / "rename-links.img"
    create_base_image(image, {"plain": bytes(8192), "stale": bytes(4096)})
    run_guest(build, initramfs, image, "link-stage",
              guest_log_name(work, "rename-links-stage"))
    before = F2fsImage(image)
    entries = root_entries(before)
    victim = entries["stale"]
    if entries.get("alias") != victim:
        raise RuntimeError("hard link fixture did not retain the victim inode")
    patch_rename_inode(image)
    run_guest(build, initramfs, image, "rename-links",
              guest_log_name(work, "rename-links"))
    fsck_output = fsck_clean(image, work / "rename-links.fsck.log")
    after = F2fsImage(image)
    entries = root_entries(after)
    if entries.get("stale") != entries.get("plain") or entries.get("alias") != victim:
        raise RuntimeError("recovery changed the wrong hard-link dentry")
    _, ino, inode_block = after.nat_lookup(victim)
    if ino != victim or not inode_block:
        raise RuntimeError("remaining hard-link victim inode was removed")
    if le32(after.read(inode_block * BLOCK, BLOCK), 12) != 1:
        raise RuntimeError("remaining hard-link victim count is not one")
    print(f"PASS rename-links: victim {victim} retained through alias, fsck clean "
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


def test_rmdir_create_fsync(build, initramfs, work):
    image = work / "rmdir-create-fsync.img"
    create_base_image(image, {"plain": bytes(8192)}, directories=("victim",))
    before = F2fsImage(image)
    victim = root_entries(before)["victim"]
    new_ino = first_free_nid(before)
    patch_new_inode(image, b"victim", new_ino)
    run_guest(build, initramfs, image, "replace-dir",
              guest_log_name(work, "rmdir-create-fsync"))
    fsck_output = fsck_clean(image, work / "rmdir-create-fsync.fsck.log")
    after = F2fsImage(image)
    if root_entries(after).get("victim") != new_ino:
        raise RuntimeError("recovered file did not replace the removed directory")
    if after.nat_lookup(victim)[2]:
        raise RuntimeError("empty directory victim was not removed")
    root = after.read(after.nat_lookup(after.root_ino)[2] * BLOCK, BLOCK)
    if le32(root, 12) != 2:
        raise RuntimeError("parent links were not decremented for removed directory")
    print(f"PASS rmdir-create-fsync: empty victim removed, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_fallback_unsupported(build, initramfs, work):
    image = work / "fallback-unsupported.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_fsync_inode(image)
    img = F2fsImage(image)
    start = img.main_blkaddr + img.cur_node_seg[1] * 512 + img.cur_node_off[1]
    raw = bytearray(img.read(start * BLOCK, BLOCK))
    put32(raw, 80, le32(raw, 80) | 0x00000004)
    refresh_inode_checksum(img, raw)
    img.write(start * BLOCK, raw)
    with image.open("rb") as stream:
        before = hashlib.file_digest(stream, "sha256").hexdigest()
    log = guest_log_name(work, "fallback-unsupported")
    run_guest(build, initramfs, image, "fallback-ro", log)
    output = log.read_text(errors="replace")
    if "recovery fallback ro ino=4 blkaddr=" not in output:
        raise RuntimeError(f"recovery fallback warning lacks inode/block context, see {log}")
    with image.open("rb") as stream:
        after = hashlib.file_digest(stream, "sha256").hexdigest()
    if before != after:
        raise RuntimeError("read-only fallback modified the checkpoint image")
    fsck_output = fsck_clean(image, work / "fallback-unsupported.fsck.log")
    print(f"PASS fallback-unsupported: old checkpoint mounted read-only, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_fallback_no_space(build, initramfs, work):
    image = work / "fallback-no-space.img"
    create_base_image(image, {"plain": bytes(8192), "zzfill": bytes(36 << 20)})
    patch_many_reserved_dnodes(image)
    log = guest_log_name(work, "fallback-no-space")
    plain_ino = root_entries(F2fsImage(image))["plain"]
    with image.open("rb") as stream:
        before = hashlib.file_digest(stream, "sha256").hexdigest()
    run_guest(build, initramfs, image, "fallback-ro", log)
    output = log.read_text(errors="replace")
    if f"recovery fallback ro ino={plain_ino} blkaddr=" not in output or \
            "stage=estimate_blocks r=28 estimated_blocks=" not in output:
        raise RuntimeError(f"space preflight did not log the fallback context, see {log}")
    with image.open("rb") as stream:
        after = hashlib.file_digest(stream, "sha256").hexdigest()
    if before != after:
        raise RuntimeError("space fallback modified the old checkpoint image")
    fsck_output = fsck_clean(image, work / "fallback-no-space.fsck.log")
    print(f"PASS fallback-no-space: preflight mounted old checkpoint read-only, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_explicit_rw_unsupported(build, initramfs, work):
    image = work / "explicit-rw-unsupported.img"
    create_base_image(image, {"plain": bytes(8192)})
    run_guest(build, initramfs, image, "expect-rw-unsupported",
              guest_log_name(work, "explicit-rw-unsupported"))
    fsck_output = fsck_clean(image, work / "explicit-rw-unsupported.fsck.log")
    print(f"PASS explicit-rw-unsupported: explicit rw returned EOPNOTSUPP, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_nonempty_dir_fallback(build, initramfs, work):
    image = work / "nonempty-dir-fallback.img"
    create_base_image(image, {"plain": bytes(8192), "victim/child": bytes(4096)})
    patch_new_inode(image, b"victim")
    with image.open("rb") as stream:
        before = hashlib.file_digest(stream, "sha256").hexdigest()
    log = guest_log_name(work, "nonempty-dir-fallback")
    run_guest(build, initramfs, image, "fallback-ro", log)
    output = log.read_text(errors="replace")
    if "recovery fallback ro ino=" not in output or \
            "stage=apply_dentries r=95" not in output:
        raise RuntimeError(f"non-empty victim did not fall back read-only, see {log}")
    with image.open("rb") as stream:
        after = hashlib.file_digest(stream, "sha256").hexdigest()
    if before != after:
        raise RuntimeError("non-empty-directory fallback modified the old checkpoint")
    print("PASS nonempty-dir-fallback: rejected with ENOTSUP and mounted read-only",
          flush=True)


def test_bad_dentry_name_fallback(build, initramfs, work, name, label):
    image = work / f"{label}.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_new_inode(image, name)
    with image.open("rb") as stream:
        before = hashlib.file_digest(stream, "sha256").hexdigest()
    log = guest_log_name(work, label)
    run_guest(build, initramfs, image, "fallback-ro", log)
    output = log.read_text(errors="replace")
    if "recovery fallback ro ino=5 blkaddr=" not in output or \
            "stage=apply_dentries r=117" not in output:
        raise RuntimeError(f"malformed dentry did not fall back read-only, see {log}")
    with image.open("rb") as stream:
        after = hashlib.file_digest(stream, "sha256").hexdigest()
    if before != after:
        raise RuntimeError("malformed-name fallback modified the old checkpoint")
    print(f"PASS {label}: malformed name rejected and mounted read-only", flush=True)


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
    run_guest(build, initramfs, image, "write-marker",
              guest_log_name(work, "old-version-checkpoint"))
    checkpoint = F2fsImage(image)
    if not checkpoint.cp_flags & CP_CRC_RECOVERY:
        raise RuntimeError("old-version fixture requires CP_CRC_RECOVERY")
    patch_fsync_inode(image)
    img = F2fsImage(image)
    start = img.main_blkaddr + img.cur_node_seg[1] * 512 + img.cur_node_off[1]
    raw = bytearray(img.read(start * BLOCK, BLOCK))
    cpver = le64(raw, 4084)
    put64(raw, 4084, (cpver & 0xFFFFFFFF00000000) |
          ((cpver - 1) & 0xFFFFFFFF))
    refresh_inode_checksum(img, raw)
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
    with image.open("rb") as stream:
        before = hashlib.file_digest(stream, "sha256").hexdigest()
    run_guest(build, initramfs, image, "fallback-ro", log)
    output = log.read_text(errors="replace")
    if "recovery fallback ro ino=4 blkaddr=" not in output or \
            "stage=find_fsync r=117" not in output:
        raise RuntimeError(f"looped chain did not fall back read-only, see {log}")
    with image.open("rb") as stream:
        after = hashlib.file_digest(stream, "sha256").hexdigest()
    if before != after:
        raise RuntimeError("loop fallback modified the old checkpoint image")
    print("PASS chain-cycle: old checkpoint mounted read-only after EUCLEAN", flush=True)


def test_bad_orphan(build, initramfs, work):
    image = work / "bad-orphan.img"
    create_base_image(image, {"plain": bytes(8192)})
    run_guest(build, initramfs, image, "orphan-stage",
              guest_log_name(work, "bad-orphan-stage"))
    patch_bad_orphan(image)
    log = guest_log_name(work, "bad-orphan")
    with image.open("rb") as stream:
        before = hashlib.file_digest(stream, "sha256").hexdigest()
    run_guest(build, initramfs, image, "fallback-orphan", log)
    output = log.read_text(errors="replace")
    if "recovery fallback ro ino=" not in output or \
            "stage=load_orphans r=117" not in output:
        raise RuntimeError(f"bad orphan did not fall back read-only, see {log}")
    with image.open("rb") as stream:
        after = hashlib.file_digest(stream, "sha256").hexdigest()
    if before != after:
        raise RuntimeError("bad-orphan fallback modified the old checkpoint image")
    print("PASS bad-orphan: old checkpoint mounted read-only after EUCLEAN", flush=True)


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



def test_truncate_keep_size_reserve(build, initramfs, work):
    image = work / "truncate-keep-size-reserve.img"
    create_base_image(image, {"plain": bytes((923 + 2) * BLOCK)})
    img = F2fsImage(image)
    _, ino, inode_block = img.nat_lookup(4)
    if ino != 4 or not inode_block:
        raise RuntimeError("seed plain file is not inode 4")
    inode = bytearray(img.read(inode_block * BLOCK, BLOCK))
    # For a file this long sload.f2fs leaves addresses of no block in the
    # area it reserved for inline xattrs; an inode without xattrs has zeroes.
    inode[4052 - inode_layout(inode)[1] * 4:4052] = bytes(inode_layout(inode)[1] * 4)
    refresh_inode_checksum(img, inode)
    img.write(inode_block * BLOCK, inode)
    dnode_nid = le32(inode, 4052)
    if not dnode_nid:
        raise RuntimeError("plain file lacks committed direct node noffset=1")
    _, dino, dnode_block_old = img.nat_lookup(dnode_nid)
    if dino != 4 or not dnode_block_old:
        raise RuntimeError("committed direct node missing in NAT")
    dnode = bytearray(img.read(dnode_block_old * BLOCK, BLOCK))
    if not le32(dnode, 0):
        raise RuntimeError("committed direct node slot 0 is empty")
    node_blocks = warm_node_blocks(img, 2)
    put64(inode, 16, BLOCK)
    inode[2] |= 0x10
    inode[348:360] = b"\0" * 12
    set_node_footer(inode, ino, ino, 0, NODE_COLD | NODE_FSYNC,
                    img.node_cp_version(), node_blocks[1])
    refresh_inode_checksum(img, inode)
    img.write(node_blocks[0] * BLOCK, inode)
    put32(dnode, 0, 0xFFFFFFFF)
    put32(dnode, 4, 0)
    set_node_footer(dnode, dnode_nid, ino, 1, NODE_COLD | NODE_FSYNC,
                    img.node_cp_version(), 0)
    img.write(node_blocks[1] * BLOCK, dnode)
    run_guest(build, initramfs, image, "truncate-keep-size-reserve",
              guest_log_name(work, "truncate-keep-size-reserve"))
    fsck_output = fsck_clean(image, work / "truncate-keep-size-reserve.fsck.log")
    after = F2fsImage(image)
    after_inode = after.read(after.nat_lookup(4)[2] * BLOCK, BLOCK)
    if le64(after_inode, 16) != BLOCK:
        raise RuntimeError(f"expected truncated i_size=4096, got {le64(after_inode, 16)}")
    after_dnid = le32(after_inode, 4052)
    if not after_dnid:
        raise RuntimeError("direct node was unexpectedly removed")
    after_dnode = after.read(after.nat_lookup(after_dnid)[2] * BLOCK, BLOCK)
    slot0 = le32(after_dnode, 0)
    if slot0 != 0xFFFFFFFF:
        raise RuntimeError(f"KEEP_SIZE NEW_ADDR reservation erased by tail punch: slot0={slot0:#x}")
    if le32(after_dnode, 4) != 0:
        raise RuntimeError("tail slot 1 beyond EOF was not punched")
    print(f"PASS truncate-keep-size-reserve: i_size=4096, slot0=NEW_ADDR retained, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def test_bad_inode_chksum(build, initramfs, work):
    image = work / "bad-inode-chksum.img"
    create_base_image(image, {"plain": bytes(8192)})
    patch_fsync_inode(image)
    img = F2fsImage(image)
    start = img.main_blkaddr + img.cur_node_seg[1] * 512 + img.cur_node_off[1]
    raw = bytearray(img.read(start * BLOCK, BLOCK))
    raw[16] ^= 0x01
    img.write(start * BLOCK, raw)
    with image.open("rb") as stream:
        before = hashlib.file_digest(stream, "sha256").hexdigest()
    log = guest_log_name(work, "bad-inode-chksum")
    run_guest(build, initramfs, image, "fallback-ro", log)
    with image.open("rb") as stream:
        after = hashlib.file_digest(stream, "sha256").hexdigest()
    if before != after:
        raise RuntimeError("corrupt logged inode checksum was replayed instead of refused")
    fsck_output = fsck_clean(image, work / "bad-inode-chksum.fsck.log")
    print(f"PASS bad-inode-chksum: corrupt logged inode refused, checkpoint preserved, fsck clean "
          f"({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


def dir_raw_entries(img, dir_ino):
    _, ino, block = img.nat_lookup(dir_ino)
    if ino != dir_ino or not block:
        raise RuntimeError(f"directory inode {dir_ino} missing")
    raw = img.read(block * BLOCK, BLOCK)
    extra, _, direct = inode_layout(raw)
    entries = []
    for slot in range(direct):
        dirblk = le32(raw, 360 + extra + slot * 4)
        if not dirblk:
            continue
        data = img.read(dirblk * BLOCK, BLOCK)
        cursor = 0
        while cursor < 214:
            if not (data[cursor // 8] & (1 << (cursor % 8))):
                cursor += 1
                continue
            off = 30 + cursor * 11
            e_ino = le32(data, off + 4)
            e_len = le16(data, off + 8)
            slots = (e_len + 7) // 8
            name_off = 30 + 214 * 11 + cursor * 8
            raw_name = data[name_off:name_off + e_len]
            entries.append((raw_name, e_ino))
            cursor += max(slots, 1)
    return entries


def write_inline_fscrypt_v2(block, key_id, nonce):
    extra, xattrs, _ = inode_layout(block)
    block[2] |= 0x04
    block[3] |= 0x01
    if xattrs < 50:
        xattrs = 50
        put16(block, 362, xattrs)
    xoff = 360 + (923 - xattrs) * 4
    ctx = bytes([2, 1, 4, 0, 0, 0, 0, 0]) + key_id + nonce
    xb = bytearray(xattrs * 4)
    put32(xb, 0, 0xF2F52011)
    put32(xb, 4, 1)
    xb[24] = 9
    xb[25] = 1
    put16(xb, 26, len(ctx))
    xb[28] = ord("c")
    xb[29:29 + len(ctx)] = ctx
    block[xoff:xoff + len(xb)] = xb
    return extra, xattrs


def test_encrypted_dentry(build, initramfs, work):
    image = work / "encrypted-dentry.img"
    create_base_image(image, {"plain": bytes(8192)}, directories=("enc",),
                      extra_features="encrypt")
    img = F2fsImage(image)
    entries = root_entries(img)
    enc_ino = entries.get("enc")
    plain_ino = entries.get("plain")
    if not enc_ino or not plain_ino:
        raise RuntimeError("base encrypted-dentry fixture missing /enc or /plain")
    key_id = bytes(range(0x11, 0x21))
    _, _, enc_blk = img.nat_lookup(enc_ino)
    enc_raw = bytearray(img.read(enc_blk * BLOCK, BLOCK))
    write_inline_fscrypt_v2(enc_raw, key_id, bytes(range(0x31, 0x41)))
    refresh_inode_checksum(img, enc_raw)
    img.write(enc_blk * BLOCK, enc_raw)
    fsck_clean(image, work / "encrypted-dentry-pre.fsck.log")

    _, _, plain_blk = img.nat_lookup(plain_ino)
    child = bytearray(img.read(plain_blk * BLOCK, BLOCK))
    new_ino = first_free_nid(img)
    data_dst = warm_data_blocks(img, 1)[0]
    node_dst = warm_node_blocks(img, 1)[0]
    expected_data = bytes((index * 29 + 17) & 0xFF for index in range(BLOCK))
    raw_name = b"enc/\x00cipher12345"
    img.write(data_dst * BLOCK, expected_data)
    child[3] = (child[3] | 0x01) & ~0x16
    cextra, xattrs = write_inline_fscrypt_v2(child, key_id, bytes(range(0x51, 0x61)))
    direct = 923 - cextra // 4 - xattrs
    child[360 + cextra:360 + cextra + direct * 4] = b"\0" * (direct * 4)
    put16(child, 0, 0o100644)
    put32(child, 12, 1)
    put64(child, 16, 123)
    put64(child, 24, 2)
    put32(child, 76, 0)
    put32(child, 84, enc_ino)
    put32(child, 88, len(raw_name))
    child[92:92 + 255] = b"\0" * 255
    child[92:92 + len(raw_name)] = raw_name
    child[348:360] = b"\0" * 12
    put32(child, 360 + cextra, data_dst)
    set_node_footer(child, new_ino, new_ino, 0,
                    NODE_COLD | NODE_FSYNC | NODE_DENT,
                    img.node_cp_version(), 0)
    refresh_inode_checksum(img, child)
    img.write(node_dst * BLOCK, child)

    run_guest(build, initramfs, image, "encrypted",
              guest_log_name(work, "encrypted-dentry"))
    fsck_output = fsck_clean(image, work / "encrypted-dentry.fsck.log")
    recovered = F2fsImage(image)
    found = [ino for name, ino in dir_raw_entries(recovered, enc_ino)
             if name == raw_name]
    if found != [new_ino]:
        raise RuntimeError(f"encrypted dentry {raw_name!r} not recovered in /enc (got {found})")
    _, cino, cblk = recovered.nat_lookup(new_ino)
    if cino != new_ino or not cblk:
        raise RuntimeError("recovered encrypted child inode missing from NAT")
    craw = recovered.read(cblk * BLOCK, BLOCK)
    if not craw[2] & 0x04:
        raise RuntimeError("recovered encrypted child inode lost encryption flag")
    rextra, _, _ = inode_layout(craw)
    rblk = le32(craw, 360 + rextra)
    if not rblk or recovered.read(rblk * BLOCK, BLOCK) != expected_data:
        raise RuntimeError("recovered encrypted child data block mismatch")
    print(f"PASS encrypted-dentry: keyless recovery of encrypted ciphertext "
          f"(len={len(raw_name)}, slash=True, nul=True), "
          f"fsck clean ({fsck_output.count('[Ok..]')} Ok checks)", flush=True)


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
                                           "encrypted", "fsync-rounds", "bad-crc",
                                           "recovered-link-count",
                                           "reserved-write", "reserved-truncate",
                                           "reserved-replay-data", "reserved-replay-null",
                                           "orphan-reserved-retry", "reused-free-nat",
                                           "inode-xattr-allocation-order", "xattr-only",
                                           "two-victim-replacements",
                                           "dnode-only-extension", "dnode-after-inode",
                                           "dnode-keep-size", "main-end-chain",
                                           "reserve-hole", "unmarked-dent",
                                           "rename-links", "rmdir-create-fsync",
                                           "fallback-unsupported", "nonempty-dir-fallback",
                                           "explicit-rw-unsupported",
                                           "bad-dentry-slash", "bad-dentry-nul",
                                           "fallback-no-space",
                                           "truncate-keep-size-reserve",
                                           "bad-inode-chksum",
                                           "encrypted-dentry"),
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
                          "compact", "encrypted", "fsync-rounds", "bad-crc",
                          "recovered-link-count", "reserve-hole", "unmarked-dent", "rename-links",
                          "reserved-write", "reserved-truncate", "reserved-replay-data",
                          "reserved-replay-null", "orphan-reserved-retry", "reused-free-nat",
                          "inode-xattr-allocation-order", "xattr-only", "two-victim-replacements",
                          "dnode-only-extension", "dnode-after-inode", "dnode-keep-size",
                          "main-end-chain",
                          "rmdir-create-fsync", "fallback-unsupported",
                          "explicit-rw-unsupported",
                          "nonempty-dir-fallback", "bad-dentry-slash", "bad-dentry-nul",
                          "fallback-no-space",
                          "truncate-keep-size-reserve", "bad-inode-chksum",
                          "encrypted-dentry"]
    for case in cases:
        if case == "fsync":
            test_fsync(build, initramfs, args.work, case, False)
        elif case == "fsync-dirty":
            test_fsync(build, initramfs, args.work, case, True)
        elif case == "dentry":
            test_dentry(build, initramfs, args.work)
        elif case == "recovered-link-count":
            test_recovered_link_count(build, initramfs, args.work)
        elif case == "reserved-write":
            test_reserved_write(build, initramfs, args.work)
        elif case == "reserved-truncate":
            test_reserved_truncate(build, initramfs, args.work)
        elif case == "reserved-replay-data":
            test_reserved_replay(build, initramfs, args.work, True)
        elif case == "reserved-replay-null":
            test_reserved_replay(build, initramfs, args.work, False)
        elif case == "orphan-reserved-retry":
            test_orphan_reserved_retry(build, initramfs, args.work)
        elif case == "reused-free-nat":
            test_reused_free_nat(build, initramfs, args.work)
        elif case == "inode-xattr-allocation-order":
            test_inode_xattr_allocation_order(build, initramfs, args.work)
        elif case == "xattr-only":
            test_xattr_only(build, initramfs, args.work)
        elif case == "two-victim-replacements":
            test_two_victim_replacements(build, initramfs, args.work)
        elif case == "dnode-only-extension":
            test_dnode_extension(build, initramfs, args.work, case, False)
        elif case == "dnode-after-inode":
            test_dnode_extension(build, initramfs, args.work, case, True)
        elif case == "dnode-keep-size":
            test_dnode_extension(build, initramfs, args.work, case, True, True)
        elif case == "main-end-chain":
            test_main_end_chain(build, initramfs, args.work)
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
        elif case == "fsync-rounds":
            test_fsync_rounds(build, initramfs, args.work)
        elif case == "bad-crc":
            test_bad_crc(build, initramfs, args.work)
        elif case == "reserve-hole":
            test_reserved_new_addr(build, initramfs, args.work)
        elif case == "unmarked-dent":
            test_unmarked_dent(build, initramfs, args.work)
        elif case == "rename-links":
            test_rename_links(build, initramfs, args.work)
        elif case == "rmdir-create-fsync":
            test_rmdir_create_fsync(build, initramfs, args.work)
        elif case == "fallback-unsupported":
            test_fallback_unsupported(build, initramfs, args.work)
        elif case == "explicit-rw-unsupported":
            test_explicit_rw_unsupported(build, initramfs, args.work)
        elif case == "fallback-no-space":
            test_fallback_no_space(build, initramfs, args.work)
        elif case == "nonempty-dir-fallback":
            test_nonempty_dir_fallback(build, initramfs, args.work)
        elif case == "bad-dentry-slash":
            test_bad_dentry_name_fallback(build, initramfs, args.work,
                                          b"bad/name", case)
        elif case == "bad-dentry-nul":
            test_bad_dentry_name_fallback(build, initramfs, args.work,
                                          b"bad\0name", case)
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
        elif case == "truncate-keep-size-reserve":
            test_truncate_keep_size_reserve(build, initramfs, args.work)
        elif case == "bad-inode-chksum":
            test_bad_inode_chksum(build, initramfs, args.work)
        elif case == "encrypted-dentry":
            test_encrypted_dentry(build, initramfs, args.work)
    print(f"F2FS-RECOVERY: {len(cases)} passed, 0 failed")


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"f2fs-recovery: {error}", file=sys.stderr)
        raise SystemExit(1)

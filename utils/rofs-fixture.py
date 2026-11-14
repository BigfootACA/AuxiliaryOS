#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Normalize and inspect the read-only filesystem fixture without mounting."""

import hashlib
import hmac
from pathlib import Path
import struct
import sys
import time
import zlib


FIXED_EPOCH = 1577836800
F2FS_BLOCK_SIZE = 4096
F2FS_INLINE_XATTR = 0x01
F2FS_EXTRA_ATTR = 0x20
F2FS_INODE_CHKSUM = 0x20
F2FS_FLEXIBLE_INLINE_XATTR = 0x40
F2FS_INODE_ADDR_OFFSET = 360
F2FS_NODE_FOOTER_OFFSET = 4072
F2FS_DEF_ADDRS_PER_INODE = 923
F2FS_XATTR_MAGIC = 0xF2F52011
F2FS_SUPER_MAGIC = 0xF2F52010
FSCRYPT_CONTEXT_V2 = 2
FSCRYPT_MODE_AES_256_XTS = 1
FSCRYPT_MODE_AES_256_CTS = 4
MASTER_KEY = bytes.fromhex(
    "00112233445566778899aabbccddeeff"
    "0f1e2d3c4b5a69788796a5b4c3d2e1f0"
)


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
    if len(data) != size:
        raise ValueError(f"short read at {offset:#x}")
    return bytearray(data)


def write(path, offset, data):
    with path.open("r+b") as stream:
        stream.seek(offset)
        stream.write(data)


def hkdf_sha512(master_key, context, info, size):
    prk = hmac.new(bytes(64), master_key, hashlib.sha512).digest()
    output = bytearray()
    previous = bytearray()
    counter = 1
    while len(output) < size:
        data = previous + b"fscrypt\0" + bytes((context,)) + info
        previous = bytearray(hmac.new(prk, data + bytes((counter,)),
                                      hashlib.sha512).digest())
        output.extend(previous)
        counter += 1
    return bytes(output[:size])


def fscrypt_context(label):
    identifier = hkdf_sha512(MASTER_KEY, 1, b"", 16)
    nonce = hashlib.sha256(label).digest()[:16]
    return (bytes((FSCRYPT_CONTEXT_V2, FSCRYPT_MODE_AES_256_XTS,
                   FSCRYPT_MODE_AES_256_CTS, 0, 0, 0, 0, 0)) +
            identifier + nonce)


class ExfatImage:
    def __init__(self, path):
        self.path = path
        boot = read(path, 0, 512)
        if boot[3:11] != b"EXFAT   ":
            raise ValueError("not an exFAT image")
        self.sector_size = 1 << boot[108]
        self.cluster_size = self.sector_size << boot[109]
        self.fat_offset = u32(boot, 80) * self.sector_size
        self.heap_offset = u32(boot, 88) * self.sector_size
        self.root_cluster = u32(boot, 96)

    def cluster_offset(self, cluster):
        return self.heap_offset + (cluster - 2) * self.cluster_size

    def next_cluster(self, cluster):
        return u32(read(self.path, self.fat_offset + cluster * 4, 4), 0)

    def chain(self, start):
        clusters = []
        cluster = start
        while 2 <= cluster < 0xFFFFFFF8 and cluster not in clusters:
            clusters.append(cluster)
            cluster = self.next_cluster(cluster)
            if not cluster:
                break
        if not clusters:
            raise ValueError(f"invalid exFAT cluster chain {start:#x}")
        return clusters

    def directory_entries(self, start):
        clusters = self.chain(start)
        offsets = [self.cluster_offset(cluster) for cluster in clusters]
        total = len(offsets) * self.cluster_size // 32
        current = None
        block = None
        for index in range(total):
            block_index = index * 32 // self.cluster_size
            if block_index != current:
                current = block_index
                block = read(self.path, offsets[current], self.cluster_size)
            within = index * 32 % self.cluster_size
            yield index, block[within:within + 32]

    def entry_offset(self, start, index):
        clusters = self.chain(start)
        byte = index * 32
        return self.cluster_offset(clusters[byte // self.cluster_size]) + \
            byte % self.cluster_size

    def walk(self, start):
        entries = list(self.directory_entries(start))
        index = 0
        while index < len(entries):
            _, entry = entries[index]
            if entry[0] == 0:
                break
            if entry[0] == 0x85:
                count = entry[1] + 1
                if count < 2 or index + count > len(entries):
                    raise ValueError("invalid exFAT entry set")
                entry_set = [entries[index + i][1] for i in range(count)]
                stream = entry_set[1]
                if stream[0] != 0xC0:
                    raise ValueError("invalid exFAT stream entry")
                name = bytearray()
                for secondary in entry_set[2:]:
                    if secondary[0] != 0xC1:
                        raise ValueError("invalid exFAT name entry")
                    for at in range(2, 32, 2):
                        char = u16(secondary, at)
                        if not char:
                            break
                        name.extend(chr(char).encode())
                yield start, index, entry_set, bytes(name)
                if u16(entry, 4) & 0x10:
                    yield from self.walk(u32(stream, 20))
                index += count
            else:
                index += 1

    def normalize(self):
        guid = bytes.fromhex("12345678123412341234123456789abc")
        for base in (0, 12 * self.sector_size):
            boot = read(self.path, base, self.sector_size)
            boot[120:510] = bytes(390)
            write(self.path, base, boot)
        boot_region = read(self.path, 0, 11 * self.sector_size)
        checksum = 0
        for offset, byte in enumerate(boot_region):
            if offset in (106, 107, 112):
                continue
            checksum = ((checksum << 31) | (checksum >> 1)) + byte
            checksum &= 0xFFFFFFFF
        for sector in (11, 23):
            write(self.path, sector * self.sector_size,
                  struct.pack("<I", checksum) * (self.sector_size // 4))
        for index, entry in self.directory_entries(self.root_cluster):
            if entry[0] == 0xA0 and entry[1] == 0:
                entry[6:22] = guid
                set_checksum(entry, [entry])
                write(self.path, self.entry_offset(self.root_cluster, index),
                      entry)
        for start, index, entry_set, _ in self.walk(self.root_cluster):
            primary = entry_set[0]
            filetime = time_fields(FIXED_EPOCH)
            primary[8:12] = filetime
            primary[12:16] = filetime
            primary[16:20] = filetime
            primary[20:22] = b"\0\0"
            primary[22:25] = b"\x80\x80\x80"
            set_checksum(primary, entry_set)
            for number, entry in enumerate(entry_set):
                offset = self.entry_offset(start, index + number)
                write(self.path, offset, entry)


def time_fields(epoch):
    tm = time.gmtime(epoch)
    date = ((tm.tm_year - 1980) << 9) | (tm.tm_mon << 5) | tm.tm_mday
    clock = (tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec // 2)
    return struct.pack("<HH", clock, date)


def set_checksum(primary, entries):
    primary[2:4] = bytes(2)
    checksum = 0
    for number, entry in enumerate(entries):
        for offset, byte in enumerate(entry):
            if number == 0 and offset in (2, 3):
                continue
            checksum = ((checksum << 15) | (checksum >> 1)) + byte
            checksum &= 0xFFFF
    primary[2:4] = struct.pack("<H", checksum)


def exfat_check(path):
    image = ExfatImage(path)
    for base, checksum_at in ((0, 11 * image.sector_size),
                              (12 * image.sector_size,
                               23 * image.sector_size)):
        checksum = 0
        for offset, byte in enumerate(
                read(path, base, 11 * image.sector_size)):
            if offset in (106, 107, 112):
                continue
            checksum = ((checksum << 31) | (checksum >> 1)) + byte
            checksum &= 0xFFFFFFFF
        stored = read(path, checksum_at, image.sector_size)
        if stored != struct.pack("<I", checksum) * \
                (image.sector_size // 4):
            raise ValueError("bad exFAT boot checksum")
    names = {}
    for _, _, entry_set, name in image.walk(image.root_cluster):
        names[name] = entry_set
    wanted = {
        b"manifest.txt",
        b"deep",
        "unicode-\u4e16\u754c-\u00df.txt".encode(),
        b"big.bin",
        b"sparse.bin",
        b"compressed.txt",
    }
    missing = wanted - names.keys()
    if missing:
        raise ValueError(f"exFAT fixture is missing {sorted(missing)!r}")
    for name, entry_set in names.items():
        checksum = 0
        for number, entry in enumerate(entry_set):
            for at, byte in enumerate(entry):
                if number == 0 and at in (2, 3):
                    continue
                checksum = ((checksum << 15) | (checksum >> 1)) + byte
                checksum &= 0xFFFF
        if checksum != u16(entry_set[0], 2):
            raise ValueError(f"bad exFAT checksum for {name!r}")


def f2fs_node(path, nid):
    raw = read(path, 1024, 3072)
    cp_start = u32(raw, 76)
    packs = [(cp_start, read(path, cp_start * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)),
             (cp_start + 512,
              read(path, (cp_start + 512) * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE))]
    start, cp = max(packs, key=lambda item: u64(item[1], 0))
    total, flags = u32(cp, 136), u32(cp, 132)
    summary = start + u32(cp, 140) if flags & 4 else \
        start + total - (7 if flags & 0x21 else 4)
    journal = read(path, summary * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
    offset = 0 if flags & 4 else 3584
    for index in range(u16(journal, offset)):
        position = offset + 2 + index * 13
        if u32(journal, position) == nid:
            address = u32(journal, position + 9)
            return address * F2FS_BLOCK_SIZE, \
                read(path, address * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
    bitmap = cp[196 if flags & 1024 else 192:]
    if not flags & 1024 and not u32(raw, 1664):
        bitmap = bitmap[u32(cp, 156):]
    index = nid // 455
    block = u32(raw, 84) + 2 * index - (index & 511)
    if bitmap[index // 8] & (0x80 >> (index & 7)):
        block += 512
    nat = read(path, block * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
    address = u32(nat, nid % 455 * 9 + 5)
    return address * F2FS_BLOCK_SIZE, \
        read(path, address * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)


def f2fs_entries(path, nid):
    address, inode = f2fs_node(path, nid)
    extra = u16(inode, 360) if inode[3] & F2FS_EXTRA_ATTR else 0
    sb = read(path, 1024, 3072)
    xattr = u16(inode, 362) if u32(sb, 2180) & F2FS_FLEXIBLE_INLINE_XATTR \
        and extra else 50
    if inode[3] & 4:
        region = (F2FS_DEF_ADDRS_PER_INODE - extra // 4 - xattr - 1) * 4
        count = region * 8 // 153
        bitmap = (count + 7) // 8
        names = address + F2FS_INODE_ADDR_OFFSET + extra + 4 + region - count * 8
        entries = names - count * 11
        bits = inode[F2FS_INODE_ADDR_OFFSET + extra + 4:
                     F2FS_INODE_ADDR_OFFSET + extra + 4 + bitmap]
    else:
        block = u32(inode, F2FS_INODE_ADDR_OFFSET + extra) * F2FS_BLOCK_SIZE
        count, bitmap = 214, 27
        bits = read(path, block, bitmap)
        entries = block + 30
        names = entries + count * 11
    index = 0
    while index < count:
        entry = read(path, entries + index * 11, 11)
        length = u16(entry, 8)
        if bits[index // 8] & (1 << (index & 7)) and length:
            yield (entries + index * 11, names + index * 8, u32(entry, 4),
                   read(path, names + index * 8, length), entry[:4])
            index += (length + 7) // 8
        else:
            index += 1


def f2fs_hash(name):
    def transform(buf, inputs):
        first, second = buf[:2]
        a, b, c, d = inputs
        total = 0
        for _ in range(16):
            total = (total + 0x9E3779B9) & 0xFFFFFFFF
            first = (first + (((second << 4) + a) ^
                              (second + total) ^
                              ((second >> 5) + b))) & 0xFFFFFFFF
            second = (second + (((first << 4) + c) ^
                                (first + total) ^
                                ((first >> 5) + d))) & 0xFFFFFFFF
        buf[0] = (buf[0] + first) & 0xFFFFFFFF
        buf[1] = (buf[1] + second) & 0xFFFFFFFF

    def inputs(data):
        length = len(data)
        padding = length | (length << 8)
        padding = (padding | (padding << 16)) & 0xFFFFFFFF
        values = []
        value = padding
        remaining = 4
        for index, byte in enumerate(data[:16]):
            if index % 4 == 0:
                value = padding
            value = (byte + (value << 8)) & 0xFFFFFFFF
            if index % 4 == 3:
                values.append(value)
                value = padding
                remaining -= 1
        remaining -= 1
        if remaining >= 0:
            values.append(value)
        while remaining > 0:
            remaining -= 1
            values.append(padding)
        return values

    digest = [0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476]
    while True:
        transform(digest, inputs(name))
        if len(name) <= 16:
            return digest[0]
        name = name[16:]


def f2fs_crc(data, seed=F2FS_SUPER_MAGIC):
    return zlib.crc32(data, seed ^ 0xFFFFFFFF) ^ 0xFFFFFFFF


def f2fs_normalize_journal(block, offset, entry_size, size=507):
    count = u16(block, offset)
    maximum = (size - 2) // entry_size
    if count > maximum:
        raise ValueError("invalid f2fs journal entry count")
    entries = [block[offset + 2 + index * entry_size:
                     offset + 2 + (index + 1) * entry_size]
               for index in range(count)]
    entries.sort(key=lambda entry: u32(entry, 0))
    block[offset:offset + 2] = struct.pack("<H", count)
    block[offset + 2:offset + 2 + count * entry_size] = b"".join(entries)
    block[offset + 2 + count * entry_size:offset + size] = bytes(
        size - 2 - count * entry_size)


def f2fs_normalize(path):
    for superblock_at in (1024, 5120):
        superblock = read(path, superblock_at, 3072)
        if u32(superblock, 0) != F2FS_SUPER_MAGIC:
            raise ValueError("not an f2fs image")
        struct.pack_into("<HH", superblock, 4, 1, 16)
        version = b"AuxiliaryOS rofs fixture"
        for offset in (1668, 1924):
            superblock[offset:offset + 256] = version.ljust(256, bytes(1))
        checksum = u32(superblock, 32)
        if checksum:
            value = f2fs_crc(superblock[:checksum])
            if checksum < len(superblock) - 4:
                value = f2fs_crc(superblock[checksum + 4:], value)
            struct.pack_into("<I", superblock, checksum, value)
        write(path, superblock_at, superblock)

    superblock = read(path, 1024, 3072)
    checkpoint = u32(superblock, 76)
    blocks_per_segment = 1 << u32(superblock, 20)
    segment_count_main = u32(superblock, 68)
    summary = u32(superblock, 88)
    nat_blocks = (2 * u32(superblock, 160) + 8 + F2FS_BLOCK_SIZE - 1) // \
        F2FS_BLOCK_SIZE
    for base in (checkpoint, checkpoint + blocks_per_segment):
        first = read(path, base * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
        total = u32(first, 136)
        for address in (base, base + total - 1):
            block = read(path, address * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
            struct.pack_into("<Q", block, 8, 0x1C00)
            struct.pack_into("<I", block, 28, 10)
            offset = u32(block, 164)
            value = f2fs_crc(block[:offset])
            if offset < F2FS_BLOCK_SIZE - 4:
                value = f2fs_crc(block[offset + 4:], value)
            struct.pack_into("<I", block, offset, value)
            write(path, address * F2FS_BLOCK_SIZE, block)

        compact = read(path, (base + 1) * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
        f2fs_normalize_journal(compact, 507, 78)
        write(path, (base + 1) * F2FS_BLOCK_SIZE, compact)
        for address in range(base + 2, base + total - 1):
            block = read(path, address * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
            f2fs_normalize_journal(block, 3584, 78)
            write(path, address * F2FS_BLOCK_SIZE, block)

        block = read(path, base * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
        nat = base + blocks_per_segment - nat_blocks
        nat_bits = read(path, nat * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
        nat_bits[0:4] = block[0:4]
        nat_bits[4:8] = block[offset:offset + 4]
        write(path, nat * F2FS_BLOCK_SIZE, nat_bits)

    for index in range(segment_count_main):
        address = summary + index
        block = read(path, address * F2FS_BLOCK_SIZE, F2FS_BLOCK_SIZE)
        f2fs_normalize_journal(block, 3584, 78)
        write(path, address * F2FS_BLOCK_SIZE, block)


def f2fs_find(path, start, name):
    for _, _, nid, disk_name, _ in f2fs_entries(path, start):
        if disk_name == name:
            return nid
    raise ValueError(f"missing f2fs entry {name!r}")


def f2fs_xattr_offset(inode, sb):
    extra = u16(inode, 360) if inode[3] & F2FS_EXTRA_ATTR else 0
    if not inode[3] & F2FS_INLINE_XATTR:
        raise ValueError("fixture inode has no inline xattr area")
    xattr = u16(inode, 362) if u32(sb, 2180) & F2FS_FLEXIBLE_INLINE_XATTR \
        and extra else 50
    offset = F2FS_INODE_ADDR_OFFSET + \
        (F2FS_DEF_ADDRS_PER_INODE - xattr) * 4
    if offset + xattr * 4 > F2FS_NODE_FOOTER_OFFSET:
        raise ValueError("invalid f2fs inline xattr area")
    return offset, xattr * 4


def f2fs_set_encryption(path, nid, label):
    address, inode = f2fs_node(path, nid)
    sb = read(path, 1024, 3072)
    offset, size = f2fs_xattr_offset(inode, sb)
    context = fscrypt_context(label)
    xattr = bytearray(size)
    struct.pack_into("<II", xattr, 0, F2FS_XATTR_MAGIC, 1)
    xattr[24:28] = bytes((9, 1)) + struct.pack("<H", len(context))
    xattr[28] = ord("c")
    xattr[29:29 + len(context)] = context
    inode[2] |= 0x04
    inode[offset:offset + size] = xattr
    f2fs_refresh_inode(path, inode, sb)
    write(path, address, inode)


def f2fs_refresh_inode(path, inode, sb):
    extra = u16(inode, 360) if inode[3] & F2FS_EXTRA_ATTR else 0
    if not u32(sb, 2180) & F2FS_INODE_CHKSUM or extra < 12:
        return

    def crc(seed, data):
        return zlib.crc32(data, seed ^ 0xFFFFFFFF) ^ 0xFFFFFFFF

    value = crc(0xFFFFFFFF, sb[108:124])
    value = crc(value, inode[F2FS_NODE_FOOTER_OFFSET + 4:
                              F2FS_NODE_FOOTER_OFFSET + 8])
    value = crc(value, inode[68:72])
    inode[368:372] = bytes(4)
    value = crc(value, inode)
    struct.pack_into("<I", inode, 368, value)


def f2fs_encrypt(path):
    sb = read(path, 1024, 3072)
    root = u32(sb, 96)
    encrypted = f2fs_find(path, root, b"encrypted")
    for entry_at, name_at, _, name, _ in f2fs_entries(path, encrypted):
        if name not in (b".", b".."):
            child_entry = entry_at
            child_name_at = name_at
            child_name = name
            break
    else:
        raise ValueError("encrypted directory is empty")
    ciphertext = hashlib.sha256(
        b"rofs encrypted filename\n" + child_name).digest()
    ciphertext = ciphertext[:16]
    name_hash = struct.pack("<I", f2fs_hash(ciphertext))
    write(path, child_name_at, ciphertext)
    write(path, child_entry + 8, struct.pack("<H", len(ciphertext)))
    write(path, child_entry, name_hash)
    f2fs_set_encryption(path, encrypted, b"rofs directory")
    child = f2fs_find(path, encrypted, ciphertext)
    f2fs_set_encryption(path, child, b"rofs file")


def f2fs_set_owner(path):
    sb = read(path, 1024, 3072)
    root = u32(sb, 96)
    address, inode = f2fs_node(path, f2fs_find(path, root, b"manifest.txt"))
    struct.pack_into("<II", inode, 4, 1000, 1001)
    f2fs_refresh_inode(path, inode, sb)
    write(path, address, inode)


def f2fs_set_acl(path):
    sb = read(path, 1024, 3072)
    root = u32(sb, 96)
    address, inode = f2fs_node(path, f2fs_find(path, root, b"manifest.txt"))
    offset, size = f2fs_xattr_offset(inode, sb)
    acl = (struct.pack("<IHHHHIHHHHHH", 1, 1, 6, 2, 4, 1002,
                       4, 0, 16, 4, 32, 0))
    xattr = bytearray(size)
    struct.pack_into("<II", xattr, 0, F2FS_XATTR_MAGIC, 1)
    xattr[24:28] = bytes((2, 0)) + struct.pack("<H", len(acl))
    xattr[28:28 + len(acl)] = acl
    inode[offset:offset + size] = xattr
    struct.pack_into("<H", inode, 0, (u16(inode, 0) & ~0o777) | 0o640)
    f2fs_refresh_inode(path, inode, sb)
    write(path, address, inode)


def f2fs_check(path):
    sb = read(path, 1024, 3072)
    if u16(sb, 4) != 1 or u16(sb, 6) != 16:
        raise ValueError("f2fs metadata was not normalized")
    root = u32(sb, 96)
    for name in (b"manifest.txt", b"deep", b"big.bin", b"sparse.bin",
                 b"compressed.txt"):
        f2fs_find(path, root, name)
    _, inode = f2fs_node(path, f2fs_find(path, root, b"manifest.txt"))
    if (u32(inode, 4), u32(inode, 8)) != (1000, 1001):
        raise ValueError("f2fs manifest has the wrong owner")
    offset, size = f2fs_xattr_offset(inode, sb)
    if size < 56 or inode[offset + 24:offset + 26] != b"\x02\x00":
        raise ValueError("f2fs manifest has no access ACL")
    encrypted = f2fs_find(path, root, b"encrypted")
    address, inode = f2fs_node(path, encrypted)
    if not inode[2] & 0x04:
        raise ValueError("encrypted directory lacks the encryption hint")
    entries = [entry for entry in f2fs_entries(path, encrypted)
               if entry[3] not in (b".", b"..")]
    if len(entries) != 1 or entries[0][3] == b"secret.txt":
        raise ValueError("encrypted directory entry was not transformed")
    if u32(entries[0][4], 0) != f2fs_hash(entries[0][3]):
        raise ValueError("encrypted directory entry has the wrong name hash")
    child = entries[0][2]
    _, inode = f2fs_node(path, child)
    if not inode[2] & 0x04:
        raise ValueError("encrypted file lacks the encryption hint")
    offset, _ = f2fs_xattr_offset(inode, sb)
    if (inode[offset + 24] != 9 or inode[offset + 25] != 1 or
            inode[offset + 28] != ord("c") or
            inode[offset + 29] != FSCRYPT_CONTEXT_V2 or
            inode[offset + 30] != FSCRYPT_MODE_AES_256_XTS or
            inode[offset + 31] != FSCRYPT_MODE_AES_256_CTS):
        raise ValueError("encrypted file has an invalid fscrypt context")


def main():
    if len(sys.argv) != 3:
        sys.exit("Usage: rofs-fixture.py COMMAND IMAGE")
    command, path = sys.argv[1], Path(sys.argv[2])
    if command == "normalize-exfat":
        ExfatImage(path).normalize()
    elif command == "check-exfat":
        exfat_check(path)
    elif command == "encrypt-f2fs":
        f2fs_encrypt(path)
    elif command == "owner-f2fs":
        f2fs_set_owner(path)
    elif command == "acl-f2fs":
        f2fs_set_acl(path)
    elif command == "normalize-f2fs":
        f2fs_normalize(path)
    elif command == "check-f2fs":
        f2fs_check(path)
    else:
        sys.exit(f"unknown command: {command}")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Make offline firmware byte-parity inputs; never opens a device node."""
from pathlib import Path
import argparse
import hashlib
import math
import shutil
import struct
import subprocess
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--output', type=Path, required=True)
parser.add_argument('--source', action='append', required=True,
                    metavar='LABEL=DIRECTORY')
args = parser.parse_args()
out = args.output.resolve()
source = out / 'root/fat-parity/source'
if source.exists():
    shutil.rmtree(source)
source.mkdir(parents=True, exist_ok=True)
for item in args.source:
    label, directory = item.split('=', 1)
    if not label or '/' in label or label in ('.', '..'):
        parser.error('source label must be one directory component')
    shutil.copytree(Path(directory), source / label)
odd = source / 'odd'
odd.mkdir(exist_ok=True)
for size in (1, 511, 4095, 4097, 16383, 16385, 131071, 131073, 3145745):
    data = bytes((i * 37 + (i >> 9) * 13 + (i >> 17)) & 255
                 for i in range(size))
    (odd / f'file{size}.bin').write_bytes(data)
(odd / 'file0.bin').unlink(missing_ok=True)
files = sorted(p for p in source.rglob('*') if p.is_file())
(out / 'root/fat-parity/manifest').write_text(
    ''.join(str(p.relative_to(source)) + '\n' for p in files))
(out / 'source.sha256').write_text(''.join(
    hashlib.sha256(p.read_bytes()).hexdigest() + '  ' +
    str(p.relative_to(source)) + '\n' for p in files))
stage = out / 'image'
if stage.exists():
    shutil.rmtree(stage)
shutil.copytree(source, stage, dirs_exist_ok=True)
image = out / 'firmware.img'
with image.open('wb') as stream:
    stream.truncate(716800 * 512)
subprocess.run(['mkfs.fat', '-a', '-F', '16', '-S', '4096', '-s', '4',
                '-R', '4', '-r', '256', str(image)], check=True)
subprocess.run(['mcopy', '-s', '-i', str(image), str(stage), '::/'], check=True)
with image.open('r+b') as stream:
    boot = stream.read(512)
    bps = struct.unpack_from('<H', boot, 11)[0]
    spc = boot[13]
    reserved = struct.unpack_from('<H', boot, 14)[0]
    copies = boot[16]
    roots = struct.unpack_from('<H', boot, 17)[0]
    total = struct.unpack_from('<H', boot, 19)[0] or struct.unpack_from('<I', boot, 32)[0]
    spf = struct.unpack_from('<H', boot, 22)[0]
    root_offset = (reserved + copies * spf) * bps
    root_bytes = roots * 32
    first = reserved + copies * spf + (root_bytes + bps - 1) // bps
    clusters = (total - first) // spc
    cluster_bytes = bps * spc
    stream.seek(reserved * bps)
    fat = bytearray(stream.read(spf * bps))
    def entry(cluster):
        return struct.unpack_from('<H', fat, cluster * 2)[0]
    def offset(cluster):
        return first * bps + (cluster - 2) * cluster_bytes
    used = [c for c in range(2, clusters + 2) if entry(c)]
    stride = 37
    while math.gcd(stride, clusters) != 1:
        stride += 2
    mapping = {c: 2 + ((c - 2) * stride + 1019) % clusters for c in used}
    content = {}
    for cluster in used:
        stream.seek(offset(cluster))
        content[cluster] = bytearray(stream.read(cluster_bytes))
    stream.seek(root_offset)
    root = bytearray(stream.read(root_bytes))
    seen_dirs = set()
    def directories(data):
        for at in range(0, len(data), 32):
            if data[at] == 0:
                break
            if data[at] == 0xe5 or data[at+11] == 15:
                continue
            c = struct.unpack_from('<H', data, at+26)[0]
            if data[at+11] & 16 and data[at] != ord('.') and c:
                while 2 <= c < 0xfff0 and c not in seen_dirs:
                    seen_dirs.add(c)
                    directories(content[c])
                    c = entry(c)
    directories(root)
    def relocate_directory(data):
        for at in range(0, len(data), 32):
            if data[at] == 0:
                break
            if data[at] == 0xe5 or data[at+11] == 15:
                continue
            c = struct.unpack_from('<H', data, at+26)[0]
            if c:
                struct.pack_into('<H', data, at+26, mapping[c])
    relocate_directory(root)
    for c in seen_dirs:
        relocate_directory(content[c])
    new_fat = bytearray(len(fat))
    new_fat[:4] = fat[:4]
    fragments = 0
    for old, new in mapping.items():
        nxt = entry(old)
        value = mapping[nxt] if nxt in mapping else nxt
        fragments += nxt in mapping and value != new+1
        struct.pack_into('<H', new_fat, new * 2, value)
        stream.seek(offset(new))
        stream.write(content[old])
    for copy in range(copies):
        stream.seek((reserved + copy * spf) * bps)
        stream.write(new_fat)
    stream.seek(root_offset)
    stream.write(root)
    print(f'FAT16 bps={bps} spc={spc} cluster={cluster_bytes} total={total} '
          f'data_clusters={clusters} used={len(used)} fragmented_links={fragments}')
    assert fragments > 100
    assert cluster_bytes == 16384
with (out / 'initramfs.cpio').open('wb') as archive:
    names = sorted(str(p.relative_to(out / 'root')) for p in (out / 'root').rglob('*'))
    subprocess.run(['cpio', '--null', '-o', '-H', 'newc', '--quiet'],
                   input=('\0'.join(names)+'\0').encode(), cwd=out / 'root',
                   stdout=archive, check=True)
print(f'fixture_files={len(files)} source_bytes={sum(p.stat().st_size for p in files)}')

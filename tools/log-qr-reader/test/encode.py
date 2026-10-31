#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Reference encoder for FORMAT.md.  Test/oracle only, not shipped."""
import argparse
import base64
import hashlib
import json
import math
import struct
import zlib
from pathlib import Path

import segno
from PIL import Image, ImageDraw

MAGIC = b'LQRF'
VERSION = 1
HEADER_SIZE = 32
SCHEME_XOR = 1
QR_VERSION = 25
QR_ECC = 'm'
MAX_BLOCK = 715


def xorshift32(x):
    x ^= (x << 13) & 0xffffffff
    x ^= x >> 17
    x ^= (x << 5) & 0xffffffff
    return x & 0xffffffff


def select_blocks(session_id, parity_index, source_count, degree):
    x = (session_id ^ ((0x9e3779b9 * (parity_index + 1)) & 0xffffffff)) & 0xffffffff
    if not x:
        x = 0x6d2b79f5
    used = set()
    out = []
    for _ in range(degree):
        b = 0
        for _ in range(64):
            x = xorshift32(x)
            b = x % source_count
            if b not in used:
                break
        while b in used:
            b = (b + 1) % source_count
        used.add(b)
        out.append(b)
    return out


def parity_degree(source_count):
    if source_count <= 2:
        return 1
    degree = min(7, source_count - 2)
    if degree % 2 == 0:
        degree -= 1
    return degree


def make_frame(session_id, index, block_count, source_count, block_size,
               compressed_size, total_crc, data):
    header = struct.pack(
        '<4sBBBBIHHHHIII', MAGIC, VERSION, HEADER_SIZE, SCHEME_XOR,
        parity_degree(source_count), session_id, index, block_count, source_count,
        block_size, compressed_size, zlib.crc32(data) & 0xffffffff, total_crc)
    assert len(header) == HEADER_SIZE
    return header + data


def build_frames(payload, session_id, block_size=700, parity_count=None):
    if not 1 <= block_size <= MAX_BLOCK:
        raise ValueError('block_size must be 1..%d' % MAX_BLOCK)
    compressed = zlib.compress(payload, 9)
    source_count = max(1, math.ceil(len(compressed) / block_size))
    pad = source_count * block_size - len(compressed)
    padded = compressed + bytes(pad)
    blocks = [padded[i * block_size:(i + 1) * block_size] for i in range(source_count)]
    if parity_count is None:
        parity_count = max(32, 2 * source_count + 8)
    block_count = source_count + parity_count
    if block_count > 65535:
        raise ValueError('too many blocks')
    total_crc = zlib.crc32(payload) & 0xffffffff
    degree = parity_degree(source_count)
    frames = []
    for i, block in enumerate(blocks):
        frames.append((i, make_frame(session_id, i, block_count, source_count,
                                     block_size, len(compressed), total_crc, block)))
    for p in range(parity_count):
        data = bytearray(block_size)
        for b in select_blocks(session_id, p, source_count, degree):
            for j in range(block_size):
                data[j] ^= blocks[b][j]
        index = source_count + p
        frames.append((index, make_frame(session_id, index, block_count, source_count,
                                         block_size, len(compressed), total_crc, bytes(data))))
    return {
        'compressed': compressed,
        'source_count': source_count,
        'parity_count': parity_count,
        'block_count': block_count,
        'block_size': block_size,
        'compressed_size': len(compressed),
        'total_crc': total_crc,
        'frames': frames,
    }


def render_png(qr, path, scale):
    matrix = [list(row) for row in qr.matrix]
    border = 4
    n = len(matrix)
    size = (n + 2 * border) * scale
    img = Image.new('L', (size, size), 255)
    draw = ImageDraw.Draw(img)
    for y, row in enumerate(matrix):
        for x, value in enumerate(row):
            if value:
                x0 = (x + border) * scale
                y0 = (y + border) * scale
                draw.rectangle((x0, y0, x0 + scale - 1, y0 + scale - 1), fill=0)
    img.save(path, format='PNG')


def encode_file(src, outdir, session_id=None, block_size=700, parity=None,
                scale=6, fps=8):
    payload = Path(src).read_bytes()
    if session_id is None:
        import secrets
        session_id = secrets.randbits(32) or 1
    built = build_frames(payload, session_id, block_size, parity)
    outdir = Path(outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    frames = []
    for index, frame in built['frames']:
        text = base64.urlsafe_b64encode(frame).rstrip(b'=').decode('ascii')
        assert len(text) <= 997, 'frame does not fit QR version 25-M'
        qr = segno.make_qr(text, version=QR_VERSION, error=QR_ECC, mode='byte',
                           boost_error=False)
        name = 'frame-%04d.png' % index
        render_png(qr, outdir / name, scale)
        frames.append({
            'index': index,
            'file': name,
            'frame_size': len(frame),
            'qr_chars': len(text),
            'sha256': hashlib.sha256(frame).hexdigest(),
        })
    manifest = {
        'format_version': VERSION,
        'session_id': session_id,
        'block_size': built['block_size'],
        'source_count': built['source_count'],
        'parity_count': built['parity_count'],
        'block_count': built['block_count'],
        'compressed_size': built['compressed_size'],
        'total_crc': built['total_crc'],
        'payload_size': len(payload),
        'payload_sha256': hashlib.sha256(payload).hexdigest(),
        'compressed_sha256': hashlib.sha256(built['compressed']).hexdigest(),
        'qr_version': QR_VERSION,
        'qr_error': QR_ECC.upper(),
        'qr_scale': scale,
        'fps': fps,
        'frames': frames,
    }
    (outdir / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    return manifest


def write_animation(outdir, manifest):
    page = '''<!doctype html>
<meta charset="utf-8">
<title>Log QR frames</title>
<style>
html,body{margin:0;height:100%;background:#fff;overflow:hidden}
body{display:flex;align-items:center;justify-content:center}
#wrap{text-align:center;font:14px/20px sans-serif;color:#222}
img{max-width:min(92vmin,900px);max-height:82vmin;image-rendering:pixelated}
#info{margin-top:8px}
</style>
<div id="wrap"><img id="qr"><div id="info"></div></div>
<script>
const frames = FRAMES;
const delay = 1000 / FPS;
let i = 0;
const img = document.getElementById('qr');
const info = document.getElementById('info');
function tick() {
  const f = frames[i % frames.length];
  img.src = f;
  info.textContent = 'frame ' + (i % frames.length) + ' / ' + frames.length;
  i++;
  setTimeout(tick, delay);
}
tick();
</script>
'''
    files = [f['file'] for f in manifest['frames']]
    page = page.replace('FRAMES', json.dumps(files)).replace('FPS', str(manifest['fps']))
    (Path(outdir) / 'animate.html').write_text(page)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('input')
    parser.add_argument('outdir')
    parser.add_argument('--session', type=lambda s: int(s, 0), default=None)
    parser.add_argument('--block-size', type=int, default=700)
    parser.add_argument('--parity', type=int, default=None)
    parser.add_argument('--scale', type=int, default=6)
    parser.add_argument('--fps', type=int, default=8)
    parser.add_argument('--animate', action='store_true')
    args = parser.parse_args()
    manifest = encode_file(args.input, args.outdir, args.session,
                           args.block_size, args.parity, args.scale, args.fps)
    if args.animate:
        write_animation(args.outdir, manifest)
    print('session 0x%08x: %d source + %d parity blocks, %d images' % (
        manifest['session_id'], manifest['source_count'],
        manifest['parity_count'], len(manifest['frames'])))


if __name__ == '__main__':
    main()

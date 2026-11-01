# Log QR frame format

Version 1, 2026-11-01.

This document is the contract between a kernel sender (which writes QR symbols
straight to a framebuffer) and the reader in `web/`.  The host encoder in
`test/` is the reference implementation for tests; it is not shipped.

The snapshot text is compressed as one zlib stream, split into fixed-size
blocks, and protected by a simple XOR fountain code so that losing frames only
delays reception.  All multi-byte integers are little-endian.  All arithmetic
below is unsigned 32-bit and wraps.

## QR symbol

| Property | Value |
| --- | --- |
| Symbol | QR Code Model 2, version 25 (117 x 117 modules) |
| Error correction | M (about 15 %) |
| Segment mode | byte mode, no ECI |
| Mask | automatic |
| Quiet zone | 4 modules |
| Module size | 6 px recommended, 3 px minimum |
| Frame rate | 8 frames/s recommended, 6-10 works |

The QR byte string is the **base64url** encoding (RFC 4648 section 5, `-` and
`_` alphabet, no `=` padding) of the binary frame header followed by the block
bytes.  Base64url is used because `BarcodeDetector` only returns a decoded
string; arbitrary binary bytes would be mangled by its UTF-8 conversion.  The
binary frame is unchanged by the armor.

At version 25-M the byte capacity is 997 bytes.  A 32-byte header plus a
700-byte block is 732 bytes, which is 976 base64url characters.  Senders that
want a different block size must satisfy
`ceil((32 + block_size) * 4 / 3) <= 997`, so `block_size <= 715`.

## Binary frame

The frame is exactly `32 + block_size` bytes.

| Offset | Size | Field | Meaning |
| ---: | ---: | --- | --- |
| 0 | 4 | magic | ASCII `LQRF` (`4c 51 52 46`) |
| 4 | 1 | version | 1 |
| 5 | 1 | header_size | 32 |
| 6 | 1 | scheme | 1 = XOR fountain |
| 7 | 1 | degree | source blocks per parity block, odd, see below |
| 8 | 4 | session_id | random per snapshot, nonzero recommended |
| 12 | 2 | block_index | 0 .. `block_count - 1` |
| 14 | 2 | block_count | source blocks + parity blocks |
| 16 | 2 | source_count | number of source blocks, `k` |
| 18 | 2 | block_size | bytes per block, `S` |
| 20 | 4 | compressed_size | zlib stream length, 1 .. `k * S` |
| 24 | 4 | block_crc32 | CRC-32 of all `S` bytes of this block |
| 28 | 4 | total_crc32 | CRC-32 of the uncompressed payload |
| 32 | S | data | block bytes |

Source block `i` is compressed bytes `[i * S, (i + 1) * S)`, zero padded at the
end to `S` bytes.  The padding is included in `block_crc32`.  Parity blocks are
also exactly `S` bytes.

CRC-32 is CRC-32/ISO-HDLC, the same function as zlib `crc32()`: reflected
polynomial `0xedb88320`, initial value `0xffffffff`, final XOR `0xffffffff`.

## Compression and splitting

1. Encode the snapshot as UTF-8 bytes `P`.
2. Compress `P` as a single zlib stream (RFC 1950: two-byte header, deflate
   data, Adler-32).  `compress2()` from zlib produces exactly this.
3. `k = ceil(compressed_size / S)`, at least 1.  Split the stream into `k`
   source blocks and zero-pad the last block to `S` bytes.
4. `block_count = k + r`, where `r` is a sender choice.  Recommended
   `r = max(32, 2 * k + 8)`, so about `3k` frames are sent per loop and any
   `k` complete source blocks plus a few parity frames are enough.  Frames
   `0 .. block_count - 1` are sent in order, then the sequence repeats forever.

The reader ignores the padding beyond `compressed_size` after inflating.

## XOR fountain

Source frames carry blocks `0 .. k - 1`.  Parity frame `k + p` carries one
XOR equation over source blocks:

```
parity[p] = XOR of source[b] for every b selected by select(session_id, p, k, d)
```

`d` is the header `degree` field:

```
if k <= 2: d = 1
else:      d = largest odd value <= min(7, k - 2)
```

The degree is odd so the all-ones vector is not a null vector; an even degree
would make one missing block unobservable when only parity frames are present.
Keeping `d < k - 1` for larger `k` also avoids the complement rows
`all-ones XOR e[i]`, which cover one block in every parity equation.
The selection is deterministic and identical in sender and reader:

```
xorshift32(x):
    x ^= x << 13
    x ^= x >> 17
    x ^= x << 5
    return x

seed(p):
    x = session_id ^ (0x9e3779b9 * (p + 1))
    return x ? x : 0x6d2b79f5

select(p):
    x = seed(p)
    used = {}
    for j in 0 .. d - 1:
        for attempt in 0 .. 63:
            x = xorshift32(x)
            b = x % k
            if b not in used: break
        while b in used:
            b = (b + 1) % k
        used.add(b)
        yield b
```

For `k < 7` the source loop is the main redundancy; parity blocks still cover
an odd subset of the source blocks.

The reader keeps every source block and every distinct parity frame.  Unknown
source blocks form a system of linear equations over GF(2); known source blocks
are XORed into each parity right-hand side.  Gaussian elimination recovers the
missing blocks once the equations reach rank `k`.  With the recommended `r`,
the parity set is normally full rank on its own; the reader should attempt a
solve after each new parity frame when it has at least `missing + 8` parity
equations, and whenever a source block arrives.

## Receiver checks

A frame is used only if all of these hold:

1. Base64url decodes to at least 32 bytes; magic, version, header size, scheme
   and degree are valid; `32 + block_size` equals the decoded length.
2. `block_index < block_count`, `0 < source_count <= block_count`,
   `0 < block_size`, `0 < compressed_size <= source_count * block_size`.
3. `block_crc32` matches the block bytes.
4. All frames of a session agree on `source_count`, `block_size`,
   `compressed_size` and `total_crc32`; otherwise they are different snapshots
   and the session id is stale (reject or reset).

After all source blocks are known, concatenate them, truncate to
`compressed_size`, inflate, check `total_crc32` against the uncompressed bytes,
and decode the result as UTF-8.  A snapshot is displayed only after the total
CRC passes.

Session id, received blocks, frame rate and missing indices are shown beside
the symbol by the sender's display code; they are not part of the QR payload.

## Sender display ownership

The beacon draws on its own opaque layer, above the console's plane.  While it
is up the sender takes the output exclusively: the kernel screen console and
the boot logo stop writing to that framebuffer, so a stream of new kernel log
lines cannot draw over the symbol.  The log keeps going to the kernel ring and
to the serial console; nothing is filtered and the log level is unchanged.
Releasing the beacon gives the console the screen back.

The sender prints one info line when the beacon starts and one when it stops,
with the session id, the rendered frame count and the source block count.  A
board with only a serial console can therefore confirm that a transfer is up.

## Automatic entry

`logqr.auto=<seconds>` arms automatic entry once.  The beacon starts five
seconds after the kernel reports that boot completed, but never later than the
configured number of seconds, which is an upper bound rather than a delay.  A
boot that never completes therefore still shows the beacon at the cap.  Entry
retries while the display is busy, so a console that is redrawing does not stop
it.  Entry needs a display only: no USB or input device is required, and a
triple POWER press remains the manual way in and out where input exists.

## Limits

- `block_size` 1 .. 715 for version 25-M; 700 is recommended.
- `source_count`, `block_count` 1 .. 65535 (so `k + r <= 65535`).
- `compressed_size` up to `source_count * block_size`.

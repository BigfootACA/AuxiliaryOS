# AUX provider protocol

Version 1 uses a byte stream.  A frame always starts with this 16-byte header,
followed immediately by `payload_length` bytes.  All integers are unsigned,
little-endian.  There is no alignment or padding on the wire, and the header
must never be sent by casting a C structure.

| byte offset | width | field |
| ---: | ---: | --- |
| 0 | 4 | ASCII `AUXP` |
| 4 | 2 | message type |
| 6 | 2 | flags |
| 8 | 4 | request id |
| 12 | 4 | payload length |

The payload length includes only payload bytes.  A frame is rejected when its
payload exceeds the negotiated `max_frame` or the implementation limit of 16
MiB.  `max_frame` is the maximum payload length.  Request id zero is reserved
for HELLO and FILES.  Other requests use non-zero ids.

## Handshake and direction

The device-side auxfs provider sends `HELLO` first.  Its 16-byte payload is
`u16 version`, `u16 reserved` (zero), `u32 max_frame`, and `u64 features`.
The host replies with `HELLO_REPLY` using the same payload layout.  The
negotiated version is the lower common version, the frame limit is the lower
common limit, and feature flags are the bitwise intersection.  A version or
limit that cannot be negotiated terminates the connection.

After a successful `HELLO_REPLY`, the host sends exactly one unsolicited
`FILES` frame with request id zero.  It contains the JSON file table below.
There is no FILES request. The device waits for FILES before issuing OPEN.

The device sends `OPEN`, `READ`, `STAT`, and `CLOSE`.  The host sends the
corresponding reply with the request id copied byte-for-byte.  Replies may be
interleaved across requests.  The device has at most four requests in flight
at once and must accept out-of-order replies.  Chunks belonging to one READ
request remain in stream order.

All replies, including HELLO_REPLY and ERROR, set REPLY. HELLO, FILES and
operation requests have flags zero. Only READ_REPLY can also set MORE.
An invalid reply flag or request id is a protocol error and ends the stream.

## Request lifetime

The device assigns increasing request ids starting at 1. An id is used
once on a connection. The device may send a new request when any of the
four pending slots becomes free and uses the next id. After sending id
0xffffffff, drain the pending requests and reconnect before sending
another. Id 0 is only for handshake traffic, including an ERROR rejecting
HELLO. An unknown, completed or late id in an operation reply ends
the stream with a protocol error.

The device starts an absolute monotonic deadline before sending each
request. The default is 30 seconds. The earliest pending deadline bounds
the next frame read. Receiving a fragment or a reply to a different request
does not reset any deadline. Deadline expiry or transport EOF aborts all
pending requests. The device discards partial reads and reports EIO from
then on. To cancel an in-flight request locally, close the connection and
discard all pending work.

## Request and reply payloads

The following layouts are concatenations of fields.  There is no padding or
terminating NUL byte.

| message | payload |
| --- | --- |
| `OPEN` | `u32 mode` followed by UTF-8 name of length `payload_length - 4` |
| `OPEN_REPLY` | `u64 handle` ‖ `u64 size` ‖ `u32 mode` |
| `READ` | `u64 handle` ‖ `u64 offset` ‖ `u32 length` |
| `READ_REPLY` | raw file bytes |
| `STAT` | `u64 handle` |
| `STAT_REPLY` | `u64 size` ‖ `u32 mode` ‖ `u32 reserved` |
| `CLOSE` | `u64 handle` |
| `CLOSE_REPLY` | empty |
| `ERROR` | `u32 code` followed by UTF-8 detail bytes |

`OPEN` accepts `mode = 1` (`AUX_PROVIDER_OPEN_READ`) and may additionally set
bit 1 (`AUX_PROVIDER_OPEN_SEQUENTIAL`).  All other bits are rejected.  Reply
and stat mode use bit 0 for a regular file, bit 1 for a directory, bit 8 for
readable, and bit 9 for seekable.  A manifest and artifact are regular,
readable, seekable files.  A directory is never readable through READ.

`READ_REPLY` is limited to the negotiated frame size.  If a response needs
more than one frame, every frame except the final frame has `MORE` set.  All
frames carry the same request id and contain only consecutive raw bytes.  The
last frame has `MORE` clear. For a successful non-empty read, the final total
byte count must equal the requested length. A READ exactly at EOF may instead
return one untouched, empty final frame. A READ starting before EOF must fit
entirely in the file; a range that crosses EOF is an error. A reply that has
already returned nonzero data must still finish with the exact requested total;
it cannot silently clip the request. Each MORE fragment must carry data and
leave at least one byte for a later fragment. A request may use at most 4096
reply frames. Split larger operations into READ requests that fit this bound.

After sending part of a read, the host may finish with ERROR carrying the
same id. The device retires that request and discards its partial data.
Other requests can continue after a request-level ERROR. Any frame carrying
an invalid byte count, flag or reply type closes the stream. The device
only exposes a read to its caller after the final frame validates.

## FILES JSON

The host sends one UTF-8 JSON object.  Unknown object members are ignored.
`files` is an array with unique non-empty `name` values and monotonically
increasing unsigned 32-bit `index` values. There are at most 129 entries.
Names follow the manifest's ASCII identifier syntax. Known keys and
string values are encoded literally without JSON escapes.
`kind` is `plain`, `chunked` or `sealed`.
`AUXINSTALL1.manifest`
is included as a `plain` file and is required to have role `manifest`.

```json
{"files":[{"index":0,"name":"AUXINSTALL1.manifest","role":"manifest","kind":"plain","size":512,"cipher_size":512,"cipher_sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"},{"index":1,"name":"boot.img.enc","role":"boot-image","kind":"chunked","size":1048576,"cipher_size":1048592,"cipher_sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}
```

`size` is plaintext length, `cipher_size` is the provider file length, and
`cipher_sha256` is the lowercase hexadecimal SHA-256 of the provider bytes. The
advertisement is transport metadata. Enforcing mode uses the signed file
table to authorize access and validate file contents. The
manifest file itself is verified as an AUXINSTALL1 envelope before any
artifact is opened.

For a manifest-authorized file with a hash tree, auxfs loads the complete
`<filename>.hashtree` artifact of role `hash-tree` through this provider on
the first data read. It verifies the file header, leaf size, leaf count and
data size against the signed entries, then recomputes the Merkle root and
compares it to the signed root. A tree or leaf validation failure returns
`EBADMSG`; provider short reads, EOF, timeouts, disconnects, and other
transport failures return `EIO`. For reads, auxfs fetches and verifies each
full leaf before exposing the requested bytes. A
read that crosses leaf boundaries verifies each affected leaf, including a
short final leaf. A plain file without a tree is limited to 1 MiB and its
signed plaintext chunk is checked before bytes are returned. Chunked files
authenticate each requested chunk as it is read.

## Example frames

These examples use `max_frame = 0x00100000`, request id 7, and handle
`0x1122334455667788`.

| frame | hex |
| --- | --- |
| HELLO | `4155585001000000000000001000000001000000000010000700000000000000` |
| HELLO_REPLY | `4155585002000100000000001000000001000000000010000700000000000000` |
| FILES | `415558500300000000000000c40000007b2266696c6573223a5b7b22696e646578223a302c226e616d65223a22415558494e5354414c4c312e6d616e6966657374222c22726f6c65223a226d616e6966657374222c226b696e64223a22706c61696e222c2273697a65223a31302c226369706865725f73697a65223a31302c226369706865725f736861323536223a2230303030303030303030303030303030303030303030303030303030303030303030303030303030303030303030303030303030303030303030303030303030227d5d7d` |
| OPEN | `4155585004000000070000001800000001000000415558494e5354414c4c312e6d616e6966657374` |
| READ | `41555850060000000700000014000000887766554433221100000000000000000a000000` |
| READ_REPLY, MORE | `41555850070003000700000006000000415558494e53` |
| READ_REPLY, final | `4155585007000100070000000400000054414c4c` |
| ERROR | `41555850ff7f0100070000000b000000090000006d697373696e67` |

The error example uses code 9 (`AUX_PROVIDER_E_NOT_FOUND`) and detail
`missing`.

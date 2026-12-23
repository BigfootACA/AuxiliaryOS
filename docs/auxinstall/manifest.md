# AUXINSTALL1 v1

The installer obtains the signed envelope from the provider as
`AUXINSTALL1.manifest`. The envelope retains the #15 line framing. Each
line ends with one LF byte (0x0a). There is no BOM, CR, NUL terminator or
trailing byte.

| Field | Encoding |
| --- | --- |
| Magic line | ASCII `AUXINSTALL1\n` |
| Key id line | Exactly 16 lowercase hex digits |
| Version line | Canonical positive decimal u64 signing sequence |
| Manifest length line | Canonical decimal byte count, 1 through 262144 |
| Signature length line | Literal `64\n` |
| Manifest body | Exactly the advertised number of bytes |
| Signature | Raw RFC 8032 Ed25519 signature, 64 bytes |

The signed message is every byte from the magic through the end of the
body, including the key id line and fixed signature length line. Key ids
are the first eight SHA-256 bytes of the raw 32-byte Ed25519 public key.
In enforcing mode the device uses that id to look up the manifest key
in its trust.d store. A missing key rejects the envelope.

## Rollback and recovery

The backend assigns VERSION from one globally increasing u64 sequence
every time it signs a manifest, across releases, devices and signing keys.
The server separately enforces the minimum allowed release for the model.

Preflight and a new install require VERSION to exceed the durable floor.
They only compare the value. Resume can use VERSION at or below the floor
if both VERSION and the install id match the validated transaction journal.
The begin record stores the unsigned signing sequence as `manifest_version`.
The service also checks the exact signed envelope's digest against that
journal. Without the matching VERSION and install id, the comparison
requires VERSION to exceed the floor.

The shared floor is stored at `/auxos_meta/auxinstall/version-floor` on
durable storage outside any region the plan can modify. The `auxos-meta`
mount unit selects the `auxos_meta` GPT partition under the selected boot disk
through `/dev/block/by-name/auxos_meta`. It verifies the custom GPT type and
rejects removable devices. A same-label USB or SD partition is not selected.
The unit waits for block add events without polling. The root `auxinstall`
status service starts even when metadata is absent; it logs the unavailable
floor and keeps the status endpoint available. Preflight rejects a missing
floor. Provisioning also runs when the service next loads a manifest, so a
partition mounted after service startup can be initialized on the next
preflight without a periodic retry. It creates an explicit zero-valued record
only when `/auxos_meta/auxinstall` is empty and its initialization marker is
absent.
Afterward it preserves a valid floor and a durable marker. A missing floor
with a marker, any other existing metadata, or a malformed floor fails closed;
the service never restores a deleted or damaged record to zero. If the GPT
partition is absent, the mount is unavailable and provisioning does not write
to the device. GPT partition creation is deferred to a later installer batch.
The floor format is eight
ASCII bytes `AUXFLOOR`, the u64 big-endian floor and the 32-byte SHA-256 of
those 16 bytes. A bad length, magic or digest, or a missing or unreadable
record rejects new installations; a missing or unreadable record maps to the
service I/O error (exit 6), while a malformed record maps to `EINVAL` (exit 2).
Missing state is never treated as a zero floor.

After the transaction succeeds, the service advances the floor to the
maximum of the current floor and the completed VERSION. It first makes
the successful transaction record durable, then replaces the floor
atomically, syncing the file and its parent directory before returning
success. If interrupted between those writes, service recovery reapplies
the update using the durable successful journal before admitting a new
install. Failed or aborted transactions leave the floor unchanged.

The signed binding `rollback_index` and manifest `VERSION` use this same
monotonic sequence and durable floor. A successful manifest install advances
the shared floor with its VERSION, and a persistent binding must meet the
resulting floor; neither value has an independent reset path.

The service trust store is `/etc/trust.d`. Each trusted manifest key is a
rootfs file named with its 16 lowercase hexadecimal key id and containing
exactly the raw 32-byte Ed25519 public key, with no newline or other bytes.
The service rejects symlinks, non-regular files, files writable by group or
other users, and files whose SHA-256 prefix does not match the filename.

## Body

The body is the following restricted JSON subset of YAML. Producers emit
members in the shown order, with no whitespace outside strings. Strings
use literal ASCII without escapes. Unsigned decimal integers are
unquoted, in the range 0 through 2^64 - 1, with no leading zeroes. Unknown,
missing, repeated and reordered keys cause rejection. The body ends at
the closing brace without LF.

```json
{"version":1,"install_id":"00112233-4455-6677-8899-aabbccddeeff","release_id":"release-1","plan":{"windows_target_bytes":0,"userdata_mode":"keep","default_boot":"auxiliaryos"},"files":[{"artifact_id":"00112233445566778899aabbccddeeff","role":"boot-image","name":"boot.img.enc","kind":"chunked","plain_size":1,"cipher_size":17,"cipher_sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","wrapped_cek":"<120 lowercase hex digits>","target_partition":"boot","image_sha256":"<64 lowercase hex digits>","partition_bytes":4097,"partition_sha256":"<64 lowercase hex digits>","plain_chunk_sha256":[]}]}
```

- The body version identifies the schema and is always 1.
  `install_id` is a canonical lowercase UUID. `release_id` is 1–128
  characters from `[A-Za-z0-9._-]`, starting with an alphanumeric character.
- `windows_target_bytes` is zero for an AuxiliaryOS-only install.
  `userdata_mode` is `keep`, `wipe` or `shrink`.
  `default_boot` is `auxiliaryos` or `android`.
- `files` has 1–128 entries. Names and artifact ids are unique. Names are
  1–255 ASCII characters using the release identifier alphabet and start
  with an alphanumeric character. The manifest's own reserved name is
  excluded. Artifact ids are 16 bytes encoded as 32 lowercase hex digits.
- `role` is `boot-image`, `module`, `driver-pack`, `partition-image`,
  `windows-image`, `local-file` or `hash-tree`. The running ramdisk is not
  an AUXINSTALL1 artifact and has no `ram-image` role.
- `kind` is `plain`, `chunked` (AUXCHK1) or `sealed` (AUXSEAL1 module).
  `plain_size` is the plaintext byte count. `cipher_size` and
  `cipher_sha256` describe the exact provider bytes, including every
  nonce or tag present in the file. For `plain`, both lengths equal
  `plain_size`. A `chunked` file has one tag per 1 MiB chunk, including
  one empty chunk for an empty file. A sealed module adds 28 bytes.
- `wrapped_cek` is the hex encoding of the 60-byte device CEK envelope
  for `chunked` and the empty string for the other encodings.
- `target_partition` is a logical partition label using the name
  alphabet, or the empty string if there is no direct partition target.
  The device resolves targets under its own slot and partition policy: a
  label that has `<label>_a` and `<label>_b` partitions names the slot that
  is not running, any other label must match exactly one partition, and the
  running slot and userdata are never written. A device that cannot tell its
  running slot refuses slotted targets. `boot-image` and `partition-image`
  require a target, `windows-image` may carry one, and every other role uses
  the empty string.
- `image_sha256` is the lowercase hex SHA-256 of the complete plaintext
  image, exactly `plain_size` bytes after decryption or decoding.
- `partition_bytes` and `partition_sha256` follow `target_partition`
  immediately and are parsed in that order. For a raw write (`boot-image` or
  `partition-image` with a target), the intended values are the device
  partition's exact byte size and the SHA-256 of the image followed by zero
  bytes up to that size. A raw write whose `partition_bytes` equals
  `plain_size` has no padding, so both digests must be equal. The current
  service preflight resolves the target
  and checks the plaintext size, but does not compare the local partition size
  with `partition_bytes` or verify the signed partition and image hashes.
  Those preflight and target-write checks are not implemented yet, so a
  successful preflight does not confirm that the signed partition metadata
  matches the target. Other roles
  (`windows-image`, `driver-pack`, `module`, `local-file` and `hash-tree`)
  use `partition_bytes == plain_size` and
  `partition_sha256 == image_sha256`.
- `plain_chunk_sha256` is empty or holds one lowercase hex SHA-256 for
  each 1 MiB chunk of a plain file, in ascending chunk order. An
  empty file has zero plain chunks. A plain file larger than 1 MiB must use
  a `hashtree`; a plain file without a tree is limited to 1 MiB or less.
  This tree-less 1 MiB limit applies only to `kind=plain`. `chunked` and
  `sealed` use their encoding-specific plaintext limits and are not subject
  to the hash-tree artifact's 16 MiB limit. Other encodings require an empty
  array.
- A nonempty plain file may append `"hashtree":{"name":"<filename>.hashtree","leaf_size":1048576,"root":"<64 lowercase hex digits>"}`
  after `plain_chunk_sha256`. A file with a tree must have an empty
  `plain_chunk_sha256` array. The named tree is a separate plain artifact
  with role `hash-tree`, an empty target partition and an empty
  `plain_chunk_sha256` array. Its partition fields follow the non-raw rule:
  `partition_bytes == plain_size` and `partition_sha256 == image_sha256`.
  A hash-tree artifact is exempt from the 1 MiB data-file limit, but its own
  plain tree file is limited to 16 MiB inclusive. The tree size is
  `25 + 32 * leaf_count`; a hash tree cannot declare a tree of its own and
  multi-level trees are not supported.
  The parser requires every tree to have a referring plain file.
  Auxfs consumes tree bytes internally. Keep these artifacts out of the
  exposed file list and the partition write plan.

## AUXHTREE1

The table below describes the tree file. Integers are unsigned big-endian.

| Width | Field |
| ---: | --- |
| 9 | ASCII `AUXHTREE1` |
| 4 | Leaf size, 1048576 |
| 8 | Plain file size in bytes |
| 4 | Leaf count, the file size divided by the leaf size and rounded up |
| 32 × leaf count | SHA-256 leaf hashes in file offset order |

The tree file, including this 25-byte header and every leaf hash, is limited
to 16 MiB. The limit applies to the tree artifact itself, not to the plain
data artifact it authenticates; a tree may therefore authenticate data larger
than 32767 MiB while remaining a single-level tree.

Each leaf hash is SHA-256 of byte 0x00 followed by the complete leaf data.
The last leaf can be short. At each level, pair adjacent hashes and compute
SHA-256 of byte 0x01 followed by the left and right hashes. Promote an odd
last hash unchanged. Repeat until one hash remains. A single leaf supplies
the root itself.

The Windows installer runs wimlib in a separate process with reduced
privileges. After applying the image, the installer checks SHA-256 of the
entire provider file against the signed `cipher_sha256`. A mismatch fails
the transaction before any slot activation.

In enforcing mode, the installer takes operations and file metadata from
this verified plan. Compare its binary install id and release id to the
verified session binding. A FILES advertisement or command-line value
cannot override any signed field. Before applying a plan, the installer
also checks current device state, partition policy, and transaction rules.

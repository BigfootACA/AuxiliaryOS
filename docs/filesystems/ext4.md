# ext2/ext3/ext4 support

Writes require the `rw` mount option; without it, or with `MS_RDONLY` or
`ro`, the volume mounts read-only (see
[filesystem write gates](../storage/filesystem-write-gates.md)). Ordered mode
is the default. When the driver cannot write safely, including
`data=journal`, `data=writeback`, `norecovery`, an unsupported write feature
or an unknown read-only compatibility bit, it logs the reason: a mount
without `rw` is read-only and an `rw` request fails with `EROFS`. An unknown
incompat bit rejects the mount with `ENOTSUP` because its layout cannot be
safely read. The `casefold` feature is accepted only read-only because
casefold name hashing is not implemented.
Writable journal mounts require an end-to-end flush guarantee through the
whole stacked block-device chain; a cached device or mapping whose lower
layer cannot flush logs a warning and stays read-only, while a
device that explicitly reports no volatile write cache is treated as
write-through.

## Feature matrix

| Feature | Read | Write | Notes |
|---|---|---|---|
| ext2 direct/indirect blocks | yes | yes | no journal is present |
| extents (`extent`) | yes | yes | inode-root leaf extents only |
| extent index trees | yes | no | depth above zero is read-only |
| 64-bit block numbers (`64bit`) | yes | yes | 64-byte descriptors |
| `flex_bg` | yes | yes | block placement is not optimised |
| `large_file`, `huge_file` | yes | yes | `i_size_high` follows `large_file`; the feature is enabled when a file grows past 2 GiB |
| `dir_index` | yes | yes | htree lookup, readdir and leaf insertion are supported; mutation converts non-overflowed directories to linear format |
| `dir_nlink` | yes | yes | indexed overflowed directories keep the `i_links_count=1` sentinel; mutations refuse before linearization |
| `has_journal` | yes | yes | JBD2 replay plus ordered metadata logging with pre/post-commit flushes |
| `resize_inode` | yes | yes | reserved GDT blocks and inode 7 are protected; online resize is not implemented |
| JBD2 64-bit tags and revoke records | yes | yes | 64-bit tags and big-endian u64 revoke records follow the journal feature |
| `metadata_csum` | yes | yes | super, group, bitmap, inode, dirent-tail, htree dx, xattr, extent-root and external extent-node checksums |
| `metadata_csum_seed` | yes | yes | explicit seed is honoured |
| old `uninit_bg`/`gdt_csum` | yes | no | CRC16 descriptors are verified; the write gate refuses the volume |
| `orphan_file` | yes | no | orphan-file recovery is not implemented |
| `inline_data` | no | no | inode data is not decoded |
| `bigalloc` | no | no | cluster allocation is not implemented |
| `meta_bg` | no | no | descriptor layout differs |
| `quota` (user/group) | yes | no | accounting code exists, but the write gate refuses the volume |
| `project` quota | read | no | project quota updates are not implemented |
| `casefold` | read-only | no | accepted for Android userdata; casefold directories return `EOPNOTSUPP` until Unicode name hashing is implemented |
| `encrypt` | no | no | encrypted names and data are provided by the fscrypt integration, not this driver |
| `verity` | read-only | no | feature is accepted for read-only access; per-file verity data is not authenticated |
| `ea_inode`, `dirdata`, `large_dir` | no | no | unsupported inode/directory formats |

`dir_index` lookup and readdir traverse the htree leaves, verify the dx root
and index checksums when `metadata_csum` is enabled, and reject malformed
trees. The first mutation that cannot fit in an indexed leaf rewrites a
non-overflowed directory into a valid linear layout before changing it, so
large directories can become slower after a write. The rewrite is one journal
transaction and is limited by `EXT_TX_MAX_BLOCKS` (2048 blocks, including inode
metadata) and the 64 MiB linearization allocation cap; a directory beyond
either limit returns `ENOSPC` or `E2BIG` before it is changed. Indexed
directories carrying the `dir_nlink` sentinel
(`i_links_count=1`) refuse mkdir, rmdir and cross-parent rename before
linearization so the sentinel and index flag stay intact. User and group
quota entries are preflighted for every affected inode owner, including
directory growth, rename victims and xattr block release; supported owners
are accounted by their actual uid/gid, while missing owners return
`EOPNOTSUPP` without changing the mount state. Project quota writes are
refused. Quota leaf scans cover every slot, skip all-zero entries and reject
dangling leaf references; changing uid or gid transfers the charged inode
and space between the old and new records with rollback. Ext2 volumes marked
unclean and without a journal remain read-only because the driver cannot
replay them.

The driver maintains the standard `s_last_orphan`/`i_dtime` orphan chain for
unlinked inodes that remain open. A writable mount walks and frees a clean
filesystem's orphan chain before attaching the root, and unmount releases any
remaining unlinked inodes. The chain is validated with Floyd cycle detection
and all orphan owners are quota-preflighted before cleanup. The dirty
superblock marker is persisted and flushed before the first cleanup
transaction, including on an initially clean volume with a pending list; the
filesystem is marked clean only after cleanup completes and checkpoints are
durable. If cleanup fails or an orphan owner is unsupported, the mount logs
the failure and falls back to read-only without writing metadata. A
filesystem already marked with `ERROR_FS` is not used for orphan recovery.
Orphan preflight verifies each inode's allocation bitmap checksum and bit
before dirtying the volume; a stale orphan with a clear bit falls back to
read-only with unchanged counters, data and chain, and release requires an
allocated-to-free transition. Orphans that still have links, left by an
interrupted truncate, are not finished; they stop writable admission too.

Volumes with `quota` or `uninit_bg`, including the stock Android userdata
layout, mount read-only: an explicit `rw` request returns `EROFS`. The
decision is taken from the superblock, before journal replay or orphan
cleanup, so neither writes to such a volume.

The read-only compatibility features present on Android userdata are
handled conservatively. `sparse_super`, `large_file`, `huge_file`,
`extra_isize` and `dir_nlink` are ordinary read metadata. `uninit_bg`
(`GDT_CSUM`) descriptors are checksum-verified. `project` quota is not
updated, `quota` accounting covers pre-existing user/group entries only,
`verity` data is not authenticated, and
`orphan_present` and `orphan_file` keep the volume read-only because their
recovery formats are not implemented. Standard `s_last_orphan` cleanup is
limited to clean writable mounts.

## Journal behaviour

On a writable mount the driver replays a non-empty internal journal before
attaching the root inode. It then sets `RECOVER`, performs ordered metadata
transactions, checkpoints each committed transaction, and clears `RECOVER`
on clean unmount. A transaction writes its metadata to the journal, flushes
the descriptor and data records before writing the commit block, flushes the
commit block before touching home blocks, and only then advances the journal
tail. File data is flushed before metadata commit, so a crash cannot publish
metadata that points at unwritten file data. Journal replay preserves an
existing `ERROR_FS` flag, and a revoke record revokes matching entries from
the same sequence and all earlier sequences. Revoke lookups use a hash table
instead of a per-entry linear scan. Journal sequence numbers wrap from
`UINT32_MAX` to zero like JBD2, and an internal journal whose recorded UUID
still differs after `tune2fs -U` is accepted. Replay rereads the home
superblock after applying the journal before refreshing state, incompatibility
flags, free counts and checksum seed, so a replayed `s_last_orphan` is not
overwritten by the stale pre-replay superblock. A 64-bit block number written
with a 32-bit journal tag fails with `EFBIG` instead of truncating. JBD2 64-bit
revoke records are decoded as one big-endian u64 per block and partial
records are rejected. Replay charges descriptor payload blocks against the
usable journal ring and rejects overruns before applying any prefix.
Internal journal block ranges are protected from ordinary allocation and
inode mappings while the journal inode retains access to its own log; replay
validates every non-revoked home block and rejects destinations overlapping
the journal before applying any write. A journal `s_errno` or home `ERROR_FS`
marks the filesystem damaged: the driver persists `ERROR_FS` before replay,
preserves it across replayed superblock images, clears the journal error only
after that state is durable, skips orphan recovery and keeps the volume
read-only pending repair.

Replay accepts JBD2 descriptor, commit and revoke blocks. Journal checksum
features, async commit and fast commit are not implemented; volumes carrying
those journal features mount read-only.

## Checksums

All checksums use CRC32C. The superblock seed is either the recorded
`s_checksum_seed` or CRC32C of the filesystem UUID. The driver updates the
superblock checksum, group descriptor checksum (with `metadata_csum` taking
priority over legacy `gdt_csum`), block and inode bitmap checksums, inode
checksum, dirent-tail checksums, htree dx root/node checksums, external xattr
block checksums, the checksum of extent roots stored in the inode, and the
checksum tails of external extent index and leaf blocks (validated with the
inode seed and the tail offset derived from `eh_max`). Checksum mismatches
are reported as `EIO`, never silently repaired.

## Deliberate limits

The write path is a small, synchronous subset for automatic installation:
allocation, file and directory creation/removal, sparse writes, truncation,
rename, mtime/ctime updates, `security.capability` removal inside a
transaction with a ctime update, and clean journaling. File writes reject a
request before the first metadata mutation when the extent root has no room,
the transaction block budget cannot hold the estimated metadata, or the
journal has insufficient space; these capacity errors return `ENOSPC` or
`EFBIG` without poisoning the mount. Encrypted file data bypasses the
metadata journal just like plain file data. 128-byte inodes preserve the high
16 bits of uid and gid in `osd2`. It does not implement online resize,
indexed extent insertion, delayed allocation, quota entry creation for
unknown owners, general extended-attribute mutation or external journals. Htree
leaf insertion is supported while a leaf has room; a full leaf uses the
linearization limit above. A failed transaction keeps the committed inode and
mapping size, discards staged metadata, and rejects later folio faults and
reads with `EIO`. Reserved-block accounting, per-group allocation hints, and
free-then-allocate reuse within one transaction remain follow-up work.
No current write path frees and reallocates a block within the same
transaction; splitting a large write into one transaction per block is also a
follow-up. Unaligned truncation stages the modified tail block in the
transaction, including ciphertext when encrypted, so a failed commit or
interruption preserves committed bytes. Loop devices report flush as
unsupported and cached definitions require an explicit stack capability
check; writable journal mounts on such stacks fall back to read-only.
Explicit close returns the final release error while deferred drops log it.
Primary superblock writes at mount/unmount and label changes are not
journaled; a torn primary update may require offline repair.

## Automatic-install profile API

`include/kernel/fs/ext4-profile.h` is the single source of truth for the
feature set accepted by the writable automatic-install path. The profile
requires `has_journal`, `dir_index`, `filetype`, `extent`, `64bit`,
`flex_bg`, `sparse_super`, `large_file`, `huge_file`, `dir_nlink`,
`extra_isize`, `metadata_csum` and `resize_inode`; `metadata_csum_seed`
and all other features are outside the profile. `resize_inode` reserves
enough GDT blocks for growth to 1024 times the current size, capped by
the 32-bit block-count limit and one block of descriptor pointers, as
mke2fs does by default. The API also exports `android-stock`
(`uninit_bg`, user/group quota, no 64-bit) and `android-metadata-csum`
(metadata checksums, 64-bit, no `uninit_bg`). Both Android profiles keep
their stock feature masks without `resize_inode` and use
`rw,data=ordered` as the formatter recommendation. The kernel currently
refuses `rw` on both, because they carry `quota`.

Offline grow preserves the original filesystem if a failure occurs while it
has only initialized new groups and has not changed old metadata. Once grow
changes an old bitmap, resize inode, descriptor or superblock, a later failure
clears the primary and sparse-backup superblocks; that volume needs repair.

`user/libext4.so` exports:

* `ext4_install_profile()` for the canonical name, feature masks and mount
  options.
* `ext4_android_profile()` for the stock and metadata-checksum Android
  variants.
* `ext4_write_profile_matches()` for exact feature-mask validation.
* `ext4_profile_reserved_gdt_blocks()` for the mke2fs-compatible
  `s_reserved_gdt_blocks` value from block, descriptor and group geometry.

Formatter clients link `libext4`; they must not carry a private copy of the
feature policy. The profile is a userspace formatter contract. The kernel
independently enforces every feature it can safely read or write and rejects
unsupported write features at mount time.

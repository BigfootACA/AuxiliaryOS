# ext2/ext3/ext4 support

Mount flags follow Linux semantics: without `MS_RDONLY` the filesystem is
writable, while `MS_RDONLY` or the `ro` option forces read-only. `rw` is
accepted and only changes the filesystem-specific option state. Ordered mode
is the default; `data=journal`, `data=writeback` and `norecovery` keep the
volume read-only. An unsupported write feature never falls back to writing:
the driver mounts read-only and logs the reason. A filesystem carrying the
`casefold` incompat feature is accepted only read-only; an `rw` request is
forced to read-only because casefold name hashing is not implemented.
Writable journal mounts additionally require a block device with a flush
operation; a device without one (for example the current MMC block driver)
logs a warning and falls back to read-only because `BIO_FLUSH` would be a
no-op.

## Feature matrix

| Feature | Read | Write | Notes |
|---|---|---|---|
| ext2 direct/indirect blocks | yes | yes | no journal is present |
| extents (`extent`) | yes | yes | inode-root leaf extents only |
| extent index trees | yes | no | depth above zero is read-only |
| 64-bit block numbers (`64bit`) | yes | yes | 64-byte descriptors |
| `flex_bg` | yes | yes | block placement is not optimised |
<<<<<<< HEAD
| `large_file`, `huge_file` | yes | yes | existing flag semantics preserved |
<<<<<<< HEAD
| `dir_index` | yes | yes | htree lookup, readdir and leaf insertion are supported; mutation converts non-overflowed directories to linear format |
=======
| `dir_index` | yes | yes | htree lookup, readdir and leaf insertion are supported; mutation converts non-overflowed directories to linear format |
>>>>>>> 6d83e1a922 (docs: document ext4 r3 write support behavior)
=======
| `large_file`, `huge_file` | yes | yes | `i_size_high` follows `large_file`; the feature is enabled when a file grows past 2 GiB |
| `dir_index` | yes | yes | htree lookup, readdir and leaf insertion are supported; mutation converts non-overflowed directories to linear format |
>>>>>>> 9b0a9db (docs: document ext4 r4 write support behavior)
| `dir_nlink` | yes | yes | subdirectory count still saturates at 16 bits |
| `has_journal` | yes | yes | JBD2 replay plus ordered metadata logging with pre/post-commit flushes |
| `resize_inode` | yes | yes | reserved GDT blocks and inode 7 are protected; online resize is not implemented |
| JBD2 64-bit tags and revoke records | yes | tags yes, revokes no | 64-bit tags follow the journal feature; replay accepts revokes |
| `metadata_csum` | yes | yes | super, group, bitmap, inode, dirent-tail, htree dx, xattr and extent-root checksums |
| `metadata_csum_seed` | yes | yes | explicit seed is honoured |
| old `uninit_bg`/`gdt_csum` | yes | yes | CRC16 descriptors and lazy group initialization |
| `orphan_file` | yes | no | orphan-file recovery is not implemented |
| `inline_data` | no | no | inode data is not decoded |
| `bigalloc` | no | no | cluster allocation is not implemented |
| `meta_bg` | no | no | descriptor layout differs |
| `quota` (user/group) | yes | yes | root entries are accounted; a non-root operation returns `EOPNOTSUPP` without remounting the filesystem read-only |
| `project` quota | read | no | project quota updates are not implemented |
| `casefold` | read-only | no | filesystem feature is accepted for Android userdata; casefold-flagged directories return `EOPNOTSUPP` from lookup and readdir until Unicode name hashing is implemented |
| `encrypt` | no | no | encrypted names and data are provided by the fscrypt integration, not this driver |
| `verity` | read-only | no | feature is accepted for read-only access; per-file verity data is not authenticated |
| `ea_inode`, `dirdata`, `large_dir` | no | no | unsupported inode/directory formats |

<<<<<<< HEAD
`dir_index` lookup and readdir traverse the htree leaves. The first mutation
that cannot fit in an indexed leaf rewrites a non-overflowed directory into a
valid linear layout before changing it, so large directories can become slower
after a write. The rewrite is one journal transaction and is limited by
`EXT_TX_MAX_BLOCKS` (2048 blocks, including inode metadata) and the 64 MiB
linearization allocation cap; a directory beyond either limit returns `ENOSPC`
or `E2BIG` before it is changed. Project quota and non-root inode ownership
are refused for writes. Ext2 volumes marked unclean and without a journal
remain read-only because the driver cannot replay them.
=======
`dir_index` lookup and readdir traverse the htree leaves, verify the dx root
and index checksums when `metadata_csum` is enabled, and reject malformed
trees. The first mutation that cannot fit in an indexed leaf rewrites a
non-overflowed directory into a valid linear layout before changing it, so
large directories can become slower after a write. The rewrite is one journal
transaction and is limited by `EXT_TX_MAX_BLOCKS` (2048 blocks, including inode
metadata) and the 64 MiB linearization allocation cap; a directory beyond
either limit returns `ENOSPC` or `E2BIG` before it is changed.
Project quota and non-root inode ownership are refused for writes without
changing the mount state for unrelated operations. Ext2 volumes marked
unclean and without a journal remain read-only because the driver cannot
replay them.

The driver maintains the standard `s_last_orphan`/`i_dtime` orphan chain for
unlinked inodes that remain open. A writable mount walks and frees a clean
filesystem's orphan chain before attaching the root, and unmount releases any
<<<<<<< HEAD
remaining unlinked inodes. A filesystem already marked with `ERROR_FS` is not
used for orphan recovery.
>>>>>>> 6d83e1a922 (docs: document ext4 r3 write support behavior)
=======
remaining unlinked inodes. The chain is validated with Floyd cycle detection
before the cleanup transaction starts; if cleanup fails, the mount logs the
failure and falls back to read-only instead of failing. A filesystem already
marked with `ERROR_FS` is not used for orphan recovery.
>>>>>>> 9b0a9db (docs: document ext4 r4 write support behavior)

The read-only compatibility features present on Android userdata are
handled conservatively. `sparse_super`, `large_file`, `huge_file`,
`extra_isize` and `dir_nlink` are ordinary read metadata. `uninit_bg`
(`GDT_CSUM`) descriptors are checksum-verified. `project` quota is not
updated, `quota` accounting covers root ids only, `verity` data is not authenticated, and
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
with a 32-bit journal tag fails with `EFBIG` instead of truncating.

Replay accepts JBD2 descriptor, commit and revoke blocks. Journal checksum
features, async commit and fast commit are not implemented; volumes carrying
those journal features mount read-only.

## Checksums

All checksums use CRC32C. The superblock seed is either the recorded
`s_checksum_seed` or CRC32C of the filesystem UUID. The driver updates the
superblock checksum, group descriptor checksum (with `metadata_csum` taking
priority over legacy `gdt_csum`), block and inode bitmap checksums, inode
checksum, dirent-tail checksums, htree dx root/node checksums, external xattr
block checksums, and the checksum of extent roots stored in the inode.
Checksum mismatches are reported as `EIO`, never silently repaired.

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
indexed extent insertion, delayed allocation, quota accounting for non-root
<<<<<<< HEAD
ids, extended-attribute mutation or external journals. Htree leaf insertion is
supported while a leaf has room; a full leaf uses the linearization limit above.
=======
ids, general extended-attribute mutation or external journals. Htree leaf
insertion is supported while a leaf has room; a full leaf uses the
linearization limit above. Reserved-block accounting, per-group allocation hints, and
free-then-allocate reuse within one transaction remain follow-up work.
<<<<<<< HEAD
>>>>>>> 6d83e1a922 (docs: document ext4 r3 write support behavior)
=======
No current write path frees and reallocates a block within the same
transaction; splitting a large write into one transaction per block is also a
follow-up.
>>>>>>> 9b0a9db (docs: document ext4 r4 write support behavior)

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
`rw,data=ordered` as the formatter recommendation.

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

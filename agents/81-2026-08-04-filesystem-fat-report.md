# Filesystem and FAT12/FAT16/FAT32 report

Date: 2026-08-04

## Outcome

This round completed the persistent-filesystem infrastructure and added a
writable FAT driver for FAT12, FAT16 and FAT32.  The implementation was
reviewed against Linux `fs/fat` and EDK2 `FatPkg`; two read-only reference
audits and one independent image-test implementation were delegated to
subagents.

Filesystem drivers are now discovered through the existing
`INITDATA_FILESYSTEM` initcall table.  FAT, tmpfs, devtmpfs and kifs no longer
add registration calls to `kernel_main`.

## Filesystem-layer work

- Split immutable mount sources from driver-owned superblock data.
- Reserve mount-table entries while a driver is mounting, preventing two
  concurrent mounts from both succeeding on one path.
- Keep a detached superblock alive until its last open file is released.
- Add filesystem and block-file sync callbacks.
- Replace the generic file-position spinlock with a sleepable mutex, because
  persistent filesystem callbacks can wait for block I/O.
- Add whole-disk claims shared by partitions.  A mounted filesystem excludes
  raw writable opens, writes and `BLKROSET`; repeated claims by the same
  holder remain reference counted.
- Add a fast `kernel_only_test` boot path and make the QEMU matrix run the
  complete userspace suite only once.  CPU-count, bare-root, debug, memtest
  and UEFI variants retain kernel coverage without repeating the roughly
  three-minute userspace suite.

## FAT implementation

- BPB validation with checked geometry and media-capacity bounds.
- Cluster-count type detection at the FAT12/FAT16 and FAT16/FAT32 boundaries.
- Logical-block bounce I/O for 32-byte directory entries and unaligned FAT12
  packed entries.
- FAT12 odd/even 12-bit read-modify-write, FAT16 entries, and FAT32 low-28-bit
  entries with reserved high bits preserved.
- Mirrored FAT updates plus FAT32 active-FAT handling from `ExtFlags`.
- FAT32 FSInfo next-free hints and FAT16/FAT32 clean/dirty state handling.
- Bounded cluster-chain traversal, allocation, zeroing, extension, shrinking,
  freeing, sparse-position writes and truncate zero fill.
- FAT12/16 fixed root directories and FAT32 cluster-chain roots.
- 8.3 names, NT lowercase display bits, ASCII case-insensitive lookup, strict
  UTF-8/UTF-16 conversion, validated multi-slot VFAT long names and unique
  short aliases.
- Create, lookup, readdir, read, write, truncate, unlink-open, directory
  create/remove, rename, replacement and cross-directory move.  Directory
  moves update `..` and reject descendant cycles.
- Rename preserves the source directory entry's FAT timestamp fields and
  publishes the destination before deleting the source.
- Metadata failures and corrupt chains force the mounted volume read-only.

## Validation

- `make -j4 OPTIMIZE=2 LTO=0 all`: passed in the workspace.
- Focused Cortex-A710 single-CPU QEMU boot with `fs_selftest kernel_only_test`:
  - FAT image suite: 55 passed, 0 failed.
  - Complete filesystem suite: 176 passed, 0 failed.
  - Poweroff at 0.92 seconds.
- Final Cortex-A710 single-CPU QEMU boot with initramfs and all kernel suites:
  - memory management: 257 passed, 0 failed;
  - FAT: 55 passed, 0 failed;
  - filesystem: 176 passed, 0 failed;
  - scheduler: 55 passed, 0 failed;
  - all selected driver suites: 0 failed;
  - userspace ktest: 448 passed, 0 failed;
  - clean poweroff at 167.02 seconds.
- `bash -n utils/run-tests.sh`, invalid `-j 0` handling, and
  `git diff --check`: passed.

The FAT tests use sparse synthetic block images, so the FAT32 threshold image
does not allocate a contiguous 34 MiB buffer.  They cover remount persistence,
FAT12 nibble and block-boundary cases, mirrored copies, cross-cluster I/O,
LFN reconstruction, sparse writes, truncate, rename, unlink-open, sync and
exclusive disk claims.

## Deliberate limits

- This is FAT12/16/32, not exFAT.
- FAT name lookup currently case-folds ASCII.  It validates and preserves
  non-ASCII VFAT names but does not ship a full Unicode case-folding table.
- FAT has no native POSIX ownership, permission, device-node or symlink
  metadata; the driver exposes conventional synthesized modes instead.
- The kernel mount API accepts a `gendisk` whose lifetime must cover the
  mount.  A Linux-compatible userspace `mount(2)`/`umount2(2)` ABI is not yet
  present in this kernel and was not silently stubbed in this round.
- The driver reads and preserves existing FAT timestamps during rename, but
  the current VFS stat ABI has no timestamp callbacks and newly created FAT
  entries therefore do not yet receive a wall-clock timestamp.

Generated `commands.lst` and `kernel.sym.cmd` remain untracked and have no
reachable Git history.  No remote push was performed.

## Local commits

- `a2aaa6f fs: harden persistent mount lifecycle`
- `2a44e58 block: add exclusive disk claims`
- `b76d7aa fs: register drivers through initdata`
- `38d9a66 fat: add volume and cluster primitives`
- `1799dc8 fat: implement directory and file operations`
- `9c183f5 fat: integrate driver and image regressions`
- `ebb0051 test: avoid repeated full userspace runs`

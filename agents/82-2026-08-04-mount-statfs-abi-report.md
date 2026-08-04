# Mount, statfs, and mount-identity ABI report

Date: 2026-08-04

## Outcome

This round added the Linux userspace mount path needed by `mount`, `umount`,
`df`, and `mountpoint`. It includes syscall, libc, VFS, driver, and
regression-test coverage for AArch64's asm-generic ABI and native ARM EABI.

## ABI and VFS work

- Added Linux-compatible AArch64 `mount(2)` number 40 and `umount2(2)`
  number 39. ARM EABI numbers 21 and 52 are normalized at the SVC boundary.
- Added libc `mount`, `umount`, and `umount2` wrappers.  `umount` uses
  `umount2(target, 0)`, matching the asm-generic ABI.
- Added Linux-compatible AArch64 `statfs`/`fstatfs` numbers 43/44 and
  public `struct statfs` definitions. ARM uses EABI numbers 266/267, the
  packed 84-byte `statfs64` layout, and accepts both Linux size arguments
  84 and 88; AArch64 uses the native 120-byte layout.
- Added VFS `fs_statfs` and `file_statfs` callbacks.  tmpfs/devtmpfs report
  allocator capacity, FAT reports cluster capacity and free clusters, and
  kifs reports its immutable image size.
- Added stable filesystem device numbers and inode identities.  tmpfs nodes,
  FAT cached nodes, and kifs table entries retain one inode number across
  repeated path resolution and rename.  FAT uses its block device number;
  pseudo filesystems use anonymous major-zero device numbers.
- Added a persistent source-name copy to each mounted filesystem.  The VFS
  never retains a userspace pointer or a syscall stack buffer.  FAT receives
  only the `gendisk *` obtained by opening the source with normal `FILE_READ`
  semantics and reading the bound block file's `private` field.

## Supported mount behavior

- New tmpfs mounts accept a null or display-only source string.
- New FAT mounts require a real bound block-device path.
- `MS_RDONLY`, `MS_NOSUID`, `MS_NODEV`, `MS_NOEXEC`,
  `MS_NOSYMFOLLOW`, `MS_NOATIME`, `MS_NODIRATIME`, and `MS_SILENT`
  are accepted. The VFS enforces every flag that changes observable behavior.
- Unknown flag bits return `EINVAL`.
- Known operations or policies which the VFS cannot enforce, including bind,
  move, remount, propagation, synchronous writeback, force, detach, expire,
  and no-follow unmount, return `EOPNOTSUPP` instead of being ignored.
- Non-null filesystem option data returns `EOPNOTSUPP`; no unbounded options
  blob is copied and discarded.
- kifs and devtmpfs cannot be instantiated from userspace.  A registered but
  kernel-only type returns `EOPNOTSUPP`; an unknown type returns `ENODEV`.

## Linux mount-information ABI

The first private mount-snapshot draft was removed before handoff.  Mount
enumeration now uses the standard Linux UAPI from `linux/mount.h`:

- `listmount(2)`, generic syscall 458, returns stable unique mount IDs greater
  than Linux's `1 << 31` unique-ID offset.
- `statmount(2)`, generic syscall 457, consumes those IDs and fills the Linux
  512-byte `struct statmount` followed by its offset-addressed string area.
- `struct mnt_id_req`, both 24-byte version 0 and 32-byte version 1 requests,
  is copied with Linux `copy_struct_from_user`-style size and zero-tail checks.
- Mutually exclusive namespace selectors and `STATMOUNT_BY_FD` request fields
  are validated in Linux's order before unsupported namespace modes are
  reported.
- Forward and `LISTMOUNT_REVERSE` enumeration, `LSMT_ROOT`, descendant
  filtering, and the `param` pagination cursor are implemented.
- The implemented statmount masks are `STATMOUNT_SB_BASIC`,
  `STATMOUNT_MNT_BASIC`, `STATMOUNT_MNT_ROOT`, `STATMOUNT_MNT_POINT`,
  `STATMOUNT_FS_TYPE`, `STATMOUNT_SB_SOURCE`, and
  `STATMOUNT_SUPPORTED_MASK`.  Unsupported requested fields are omitted from
  the returned mask, as on Linux.

Command-side enumeration should initialize `req.size` to
`MNT_ID_REQ_SIZE_VER1`, set `req.mnt_id = LSMT_ROOT`, read a page of IDs, then
set `req.param` to the last returned ID and repeat until `listmount` returns
fewer IDs than the page capacity.  Each ID can then be queried with one
`statmount` request for source, target, filesystem type, and basic mount/
superblock fields.

## Regression coverage

- Kernel filesystem selftests check tmpfs statfs, device separation, stable
  mount-root identity, snapshot contents, and restoration of the underlying
  path identity after unmount.
- FAT image selftests check the MSDOS magic, cluster geometry, free-space
  bounds, stable root identity, stable inode identity after the final handle
  closes, and inode preservation across rename.  Live FAT directory entries
  remain cached until unmount because FAT has no persistent on-disk inode
  number.
- Userspace ktest checks raw syscalls and libc wrappers, bad pointers, unknown
  and unsupported flags, duplicate mount, statfs/fstatfs parity, ARM size
  validation, stable `st_dev`/`st_ino`, listmount/statmount contents and error
  paths, errno translation, and successful tmpfs mount/unmount lifecycle.
- Ordinary unmount now returns `EBUSY` for the global root, descendant
  mounts, and open files. A boot-only root replacement entry keeps initramfs
  replacement possible without exposing root detach to userspace.

## Validation

- `git diff --check`: passed.
- Complete in-tree ARM Cortex-A7 and AArch64 O2/LTO=0 builds passed; the ARM
  DTB target passed.
- The final QEMU matrix passed `84 checks, 0 failures` in 295.47 seconds.
- Userspace reported `587 passed, 0 failed`; the ext integration reported
  `75 passed, 0 failed`; all three host-side images passed `e2fsck -fn`.

This kernel has one mount namespace.  `mnt_ns_fd` and `mnt_ns_id` selection,
and `STATMOUNT_BY_FD`, therefore return `EOPNOTSUPP`; they are not advertised
through `STATMOUNT_SUPPORTED_MASK`.  Propagation is reported as private and
peer/master/idmap information is not implemented.

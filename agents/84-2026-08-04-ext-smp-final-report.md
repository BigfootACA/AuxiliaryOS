# Ext filesystem, mount ABI, and SMP final report

Date: 2026-08-04

## Outcome

This round completed the filesystem stack requested after the FAT work:

- Linux-compatible mount, unmount, sync, statfs, statmount, and listmount
  paths from the VFS through libc.
- `mount`, `umount`, `mountpoint`, and `df` applets in the shared
  toolbox ELF.
- One writable driver for compatible ext2, ext3, and ext4 filesystems.
- MBR partition exposure and startup-safe VirtIO block access for the real
  `/dev/vda1` through `/dev/vda3` integration path.
- ARM64 secondary-startup and page-table publication fixes for the intermittent
  four-CPU translation fault.

Filesystem drivers are registered through `REGISTER_FILESYSTEM_DRIVER` in
the initdata table. No per-driver registration calls were added to
`kernel_main`.

## Correctness hardening

- Normal unmount refuses the global root, descendant mounts, and filesystems
  with open files. It marks an entry unmounting across driver sync, blocks
  overlapping mount insertion, rechecks descendants and references, and
  leaves the mount intact on any race or sync error.
- A separate boot-only root replacement operation preserves the intended
  kifs-to-initramfs transition without exposing root detach to userspace.
- Mount/statfs string copying preserves `ENAMETOOLONG`; statmount/listmount
  validate the complete caller-declared result range and overflow.
- ARM EABI mount 21, sync 36, umount2 52, statfs64 266, fstatfs64 267, and
  symlinkat 331 are normalized to the internal asm-generic dispatch table.
- Ext group-array allocation checks multiplication overflow on ARM32.
- Ext tests retain a renamed sparse file and symlink across clean
  unmount/remount, verify data, zero holes, size, and metadata, then clean up.
- The bare kifs image now contains `/proc/bus/pci` mount points, so PCI procfs
  and its selftest work with or without an initramfs.

## ARM64 SMP/MMU resolution

GDB showed the failing CFI MMIO address taking an L1 translation fault even
though the physical table descriptors were complete. The early table usage
bitmap was `0xffff`: a 64-bit bitmap described 64 pages, but the image-backed
pool held only 16.

The ARM64 and ARM32 boot table pools now contain 64 pages. Page-table
descriptors use complete data-cache writeback before TLB invalidation;
secondary setup uses a local `VMALLE1`; scheduler enable publication uses
release/acquire semantics and explicitly wakes parked secondaries.

Using the exact DTB from the prior failure, 24 concurrent four-CPU startup
runs passed: 12 bare and 12 initrd, with interrupt tracing enabled.

## Test-time changes

- The expensive ext image is created only after a successful build.
- The full userspace ktest remains a single boot.
- Redundant two-CPU and duplicate debug-bare boots were removed; one- and
  four-CPU initrd/bare paths retain UP/SMP and root-filesystem coverage.
- The four remaining short direct boots share one four-way batch.
- Log scanning now rejects `FAIL:` anywhere in a timestamped kernel line.

The final matrix took 295.47 seconds. The complete userspace boot itself took
about 270 seconds, leaving roughly 25 seconds for build checks, short boots,
host image verification, and UEFI.

## Validation

- `make ARCH=arm -j4 OPTIMIZE=2 LTO=0 all device.dtb`: passed in-tree.
- `make ARCH=arm64 -j4 OPTIMIZE=2 LTO=0 all`: passed in-tree.
- Exact-DTB four-CPU startup pressure: 24 passed, 0 failed.
- Final `utils/run-tests.sh -q -k -j 4`: 84 checks, 0 failures.
- Kernel filesystem selftest: 187 passed, 0 failed on initramfs.
- Userspace ktest: 587 passed, 0 failed.
- Ext2/ext3/ext4 integration: 75 passed, 0 failed.
- Host `e2fsck -fn`: passed for all three mutated filesystems.
- Bare one- and four-CPU PCI procfs selftests: passed.
- `git diff --check` and shell syntax checks: passed.

Subagents independently audited unmount semantics and test coverage, fixed
the two toolbox option/output defects, reviewed ext persistence coverage and
test-image placement, and checked the ARM EABI numbering against
`/mnt/linux-mainline`.

No remote push was performed.

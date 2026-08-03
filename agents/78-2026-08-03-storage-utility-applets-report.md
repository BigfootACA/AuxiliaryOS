# Ktools storage utility applets report

Date: 2026-08-03

## Scope

- Added `lsblk`, `lsscsi`, `hexdump`, and `mmio` to the existing `ktools`
  multicall executable.
- Added `/bin` symbolic links for all four applets to the initramfs.
- Matched the host command-line interfaces for the options backed by the
  current kernel and libc ABIs, including long options, option permutation,
  unique long-option abbreviations, `--`, help, and version output where the
  referenced command provides it.

## Implementation

- `lsblk` and `lsscsi` enumerate block special files in `/dev`, preserve Linux
  device-number encoding, and query `BLKGETSIZE64`, `BLKSSZGET`, and `BLKROGET`.
- `lsblk` supports the ABI-backed identity, permission, size, read-only,
  logical-sector, type, and inferred parent columns. It also supports column
  selection, human/byte sizes, tree/list/raw, JSON, pairs, shell-safe keys,
  major-number filters, device-class filters, sorting, and `--sysroot`.
- `lsscsi` reports canonical major-8 `sd*` whole disks and exposes block node,
  device-number, size, logical-block, and read-only data without inventing
  topology or inquiry strings.
- `hexdump` implements all seven standard display layouts, concatenated input
  streams, skip/length suffixes, duplicate-line squeezing, `-v`, and a useful
  integer/character/offset subset of the `-e` and `-f` format language.
- `mmio` is a modified GPL-3.0 port of BigfootACA's source at commit
  `7bc4979873caef33f6adc6faec0296b9be25b2a6`. All upstream actions are present.
  The port uses exact `lseek` plus short-I/O-safe read/write loops so stores
  work with `/dev/mem` and regular files without relying on file-backed `mmap`.

## Subagent participation

- The block-tools agent implemented shared block discovery plus `lsblk` and
  `lsscsi`, then compiled and reviewed all three objects.
- The hexdump agent implemented the standard layouts, stream reader, format
  parser, squeezing, and size parsing, then performed a strict object build.
- The mmio agent ported every upstream action to positioned I/O, retained the
  upstream license and attribution, and completed object and multicall link
  checks.
- The main agent reviewed and refined the implementations, added integration,
  wrote the unified regressions, attached a real virtio-scsi disk for runtime
  coverage, and organized the focused commits.

## Regression coverage

- Verified every new applet's multicall dispatch, symbolic link, help paths,
  permuted help option, and `--` boundary.
- Exercised `lsblk` list, pairs, JSON, permissions, class and major filters,
  column listing, inferred partition parents, and an alternate root containing
  Linux block nodes.
- Exercised `lsscsi` against an attached modern virtio-scsi disk.
- Compared all seven `hexdump` standard layouts with host output and tested
  ranges, concatenated files, squeezing, `-v`, `-e`, and `-f`.
- Exercised `mmio` load, store, set, clear, fill, zero, read, write, show, watch
  startup, alignment errors, permuted options, and `--` against a regular file.
  No test accessed live physical memory.

## Verification

- `git diff --check` passed.
- In-tree `make -j4 all` passed.
- ARM64 QEMU TCG with Cortex-A710, one CPU, and an 8 MiB modern virtio-scsi disk
  completed normally and powered off.
- Memory management self-test: 257 passed, 0 failed.
- Userspace and device regression: 381 passed, 0 failed.
- The temporary SCSI image was removed after testing.
- `commands.lst` and `kernel.sym.cmd` remain ignored build products and are not
  tracked by Git.
- No changes were pushed.

## Local commits

- `70d49fa` `ktools: add lsblk and lsscsi applets`
- `29a4dee` `ktools: add hexdump applet`
- `ca15837` `ktools: port mmio applet`
- `3bc10a1` `ktools: integrate storage utility applets`
- `f091a0b` `test: cover storage utility applets`

## ABI-limited features left out

- The kernel has no sysfs, udev, SCSI generic-device API, or userspace SCSI
  topology view. Consequently `lsscsi` cannot report real H:C:T:L addresses,
  hosts/controllers, generic device nodes, vendor/model/revision inquiry data,
  WWN, transport, protection, or NVMe topology.
- `lsblk` cannot report filesystem and mount metadata, discard and topology
  attributes, zones, udev identities, serial/model/WWN/transport, or
  holder/slave graphs without additional kernel interfaces.
- `hexdump` does not implement color format qualifiers, floating-point format
  conversions, values wider than four bytes, or the entire advanced util-linux
  format grammar.
- `mmio` access to actual `/dev/mem` remains constrained by the kernel physical
  map. Its `set` and `clr` actions are read-modify-write sequences rather than
  cross-process atomic operations.

No no-op option handling was added for these items.

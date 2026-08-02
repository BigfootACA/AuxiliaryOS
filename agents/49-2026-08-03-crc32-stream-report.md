# crc32 streaming report

Date: 2026-08-03

## Scope

- The host has no installed `crc32` command, so behavior was checked against the
  existing toolbox interface and standard CRC-32 test vectors.
- Added `crc32_update()` to libc while preserving the existing `crc32()` result.
- Replaced whole-input `read_all()` use with incremental 2 KiB reads.
- Added libc `getopt_long` validation and `--` for dash-leading file names.
- Reports read, close, and output failures and continues across file operands.
- Updated help to document the end marker.

## Verification

- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `327 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- Verified the standard `abc` value `352441c2`.
- Compared file and standard-input CRCs for a string crossing multiple read
  buffers, tested a dash-leading file, rejected an option after an operand before
  output, and checked help.
- `git diff --check`
- Confirmed the worktree was clean after source commit `b79c01a`.

An operand exactly equal to `-` retains the documented standard-input meaning;
use `./-` when a literal file has that name.

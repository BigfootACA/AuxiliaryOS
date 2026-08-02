# truncate Size Control Report

Date: 2026-08-03

## Scope

This round completed the feasible host-compatible toolbox `truncate` size and
reference controls.

## Changes

- Added `-r/--reference=FILE`.
- Added `-o/--io-blocks`, using the target file's reported IO block size.
- Added `+`, `-`, `<`, `>`, `/`, and `%` SIZE modifiers for adjustment,
  limits, and multiple rounding.
- Added binary K through Q, decimal KB through QB, and binary KiB through QiB
  unit parsing with overflow checks.
- Switched parsing to libc `getopt_long`, enabling options after file operands
  and preserving `--` behavior.
- Added checked arithmetic for scaling, extension, and upward rounding. Invalid
  zero multiples and sizes outside signed 64-bit `off_t` are rejected.
- Preserved `-c/--no-create` behavior.

## Regression Coverage

- Positive and negative adjustments.
- Round down/up and maximum/minimum limits.
- Exact and adjusted reference-file sizes.
- One IO block using the kernel-reported 4096-byte block size.
- Decimal KB and binary KiB suffixes.
- Invalid zero rounding, options after operands, and dash-leading file names
  after `--`.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb` passed.
- ARM64 QEMU completed with `ktest: 305 passed, 0 failed` and normal poweroff.

## Git State

The functional source and regression test are committed as:

```text
3f4ae7b toolbox: complete truncate size controls
```

The functional commit message is ASCII-only. The worktree was clean after the
commit. No commit was pushed and no history rewrite was required.

# rm root protection report

Date: 2026-08-03

## Scope

- Compared `rm` with the host coreutils help and existing toolbox behavior.
- Added default recursive-root protection for canonical `/` operands.
- Added `--preserve-root` and `--no-preserve-root`.
- Switched `rm` to libc `getopt_long`, including option permutation and `--`.
- Reused the existing readlink canonicalizer instead of duplicating path parsing.
- Kept a final symbolic-link operand removable without following it.

## Verification

- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `319 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- `git diff --check`
- Confirmed the worktree was clean after source commit `59fd112`.

The regression test covers arbitrary option placement, `--`, both root-control
options on harmless paths, rejection of `--preserve-root=all`, canonical path
resolution, and help output. It deliberately does not execute a destructive
root-equivalent removal probe.

## Deferred host features

- `--preserve-root=all` and `--one-file-system` require reliable `st_dev` values;
  the current VFS metadata does not provide them.
- Fully race-free recursive traversal requires directory-relative identity and
  stable inode support that the current VFS ABI does not expose.
- Interactive and verbose modes, empty-directory `-d`, and recursive traversal
  pagination remain feasible follow-up batches.

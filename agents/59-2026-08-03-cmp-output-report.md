# cmp output report

Date: 2026-08-03

## Scope

- Audited every normal difference-output path in `cmp`.
- Added exact-size formatting followed by checked `full_write()` output.
- Returned status 2 for formatting, allocation, or output errors while
  retaining status 1 exclusively for successfully reported differences.
- Covered default, verbose, and print-bytes output modes.

## Verification

- `git diff --check`
- `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 343 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- Verified that default, `-l`, and `-bl` differences sent to `/dev/full`
  return trouble status 2.


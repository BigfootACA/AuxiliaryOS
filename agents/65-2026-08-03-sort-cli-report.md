# sort CLI parsing report

Date: 2026-08-03

## Scope

- Compared the implemented command line with host GNU `sort` behavior.
- Replaced the leading-options-only parser with libc `getopt_long()`.
- Added option permutation, attached short-option arguments, `--` handling and
  unique long-option abbreviations.
- Made `sort` own its argument boundary and parse `--help` locally.
- Removed the obsolete global long-option rewrites for `sort`.

## Regression coverage

- A numeric option placed after an input operand.
- The unique `--num` abbreviation for `--numeric-sort`.
- Attached `-t:` and keyed numeric ordering.
- A dash-prefixed file operand following `--`.
- Local `sort --help` dispatch.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 353 passed, 0 failed.
- Userspace init exited with status 0. The 180-second outer watchdog expired
  during the subsequent poweroff wait.
- The source and tests were committed as `4333985`.

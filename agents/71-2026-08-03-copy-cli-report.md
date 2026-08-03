# copy and link CLI parsing report

Date: 2026-08-03

## Scope

- Compared `cp`, `mv` and `ln` option placement with host GNU coreutils.
- Replaced the three leading-options-only parsers with libc `getopt_long()`.
- Added option permutation, unique long-option abbreviations and `--` handling.
- Made each applet own its argument boundary and parse `--help` locally.
- Removed their obsolete global long-option rewrites.

## Regression coverage

- `cp` and `mv` force options following a source operand.
- The unique `--for` abbreviation for `--force`.
- `ln -s TARGET -f LINK_NAME` option permutation.
- Dash-prefixed operands following `--` for `cp`, `mv` and `ln`.
- Existing same-file and descendant-destination safety checks.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 353 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `f9f4d9d`.

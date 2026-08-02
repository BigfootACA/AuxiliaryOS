# pwd path report

Date: 2026-08-03

## Scope

- Compared the applet with the host `pwd --help` interface.
- Added local `getopt_long()` handling for `-L, --logical`,
  `-P, --physical`, help, option permutation, unique abbreviations, and `--`.
- Implemented logical output from `$PWD` when it is absolute, contains no dot
  components, and resolves to the current physical directory.
- Retained physical path output as the default and as the fallback for an
  invalid or stale `$PWD`.
- Rejected every extra operand and checked output failures.
- Updated help and added focused regression coverage.

## Verification

- `git diff --check`
- `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 343 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- Verified a logical symlink path, physical resolution, invalid `$PWD`
  fallback, option abbreviation and placement, `--`, extra operands, help,
  and `/dev/full` failure.


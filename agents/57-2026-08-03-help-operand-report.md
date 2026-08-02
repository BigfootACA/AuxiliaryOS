# help operand report

Date: 2026-08-03

## Scope

- Compared option-looking operands with the host behavior of `echo`, `printf`,
  `true`, `false`, `test`, `[`, and `yes`.
- Moved help recognition into applets whose operands may legitimately be named
  `--help`, preventing the multicall dispatcher from consuming command data.
- Limited `echo`, `printf`, `true`, and `false` help to their standalone host
  forms and preserved `false --help` status 1.
- Kept `--help` usable inside `test` and `[` expressions while retaining the
  project's standalone help entry point for every applet.
- Added `getopt_long()` parsing to `yes`, including option permutation and `--`
  termination.
- Updated the all-applet help test for the host-compatible `false` status and
  added focused operand-boundary coverage.

## Verification

- `git diff --check`
- `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 341 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- Verified literal `--help` arguments for `echo` and `printf`, ignored arguments
  for `true` and `false`, `test` and `[` expressions, `yes --`, and a permuted
  `yes --help` option.

The first QEMU attempt exposed a test fixture that piped infinite `yes` output
through an applet which buffers its complete input. The final test uses
`cmp -n` to validate a fixed prefix and close the pipe deterministically.


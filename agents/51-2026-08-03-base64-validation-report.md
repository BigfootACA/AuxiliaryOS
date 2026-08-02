# base64 validation report

Date: 2026-08-03

## Scope

- Compared malformed, padded, and unpadded decode cases with the host GNU
  `base64` command.
- Accepted valid unpadded final groups containing two or three Base64 digits.
- Rejected leading, missing, and excess padding while preserving the decoded
  output prefix produced by the host command.
- Validated unused bits in one-byte and two-byte padded groups.
- Accepted adjacent padded groups and retained `--ignore-garbage` behavior.
- Replaced the local option loop with libc `getopt_long()` so options can appear
  after the file operand, `--` terminates parsing, and unambiguous long-option
  abbreviations work.
- Added focused binary-output and exit-status regression tests.

## Verification

- `git diff --check`
- `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `331 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- Confirmed the source worktree was clean after commit `18e3d90`.

The first QEMU run exposed an embedded NUL in the shell test string. The fixture
was corrected to pass a visible `\\000` escape to the shell before the successful
full run; the decoder implementation did not change for that fixture repair.

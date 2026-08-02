# tee option parsing report

Date: 2026-08-03

## Scope

- Compared toolbox `tee` with the host coreutils help and behavior.
- Replaced the prefix-only parser with libc `getopt_long`.
- Added option permutation so `tee FILE --append` behaves correctly.
- Preserved `--` so dash-leading output file names remain operands.
- Updated help to document the implemented option placement behavior.

## Verification

- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `321 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- `git diff --check`
- Confirmed the worktree was clean after source commit `c31f6e2`.

The focused regression test covers a long option after a file operand, append
output, standard output, a dash-leading file after `--`, an unknown option after
an operand, and help text.

## Follow-up

The host also provides `-p` and `--output-error[=MODE]`. Those write-error modes
are feasible with the existing signal and `EPIPE` support and remain a separate
functional batch.

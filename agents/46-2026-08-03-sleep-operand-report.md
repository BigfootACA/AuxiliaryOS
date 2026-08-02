# sleep and usleep operand report

Date: 2026-08-03

## Scope

- Compared `sleep` with host coreutils help and `usleep` with BusyBox help.
- Added the POSIX `nanosleep()` libc wrapper using the Linux syscall ABI.
- Changed `sleep` to resume only the kernel-reported remaining interval after
  `EINTR`, instead of restarting the full interval.
- Added `--` handling before, between, or after `sleep` duration operands.
- Rejected `sleep --` and repeated end markers without a duration.
- Added `usleep -- N` and strict one-operand validation.
- Updated both help entries to match the accepted operand forms.

## Verification

- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `323 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- Existing raw syscall tests verify `nanosleep` interruption and remaining time.
- Toolbox regression tests cover `--` placement, missing durations, and extra
  `usleep` operands.
- `git diff --check`
- Confirmed the worktree was clean after source commit `911089e`.

The host coreutils version option is not part of the repository-wide toolbox
version interface and was not advertised.

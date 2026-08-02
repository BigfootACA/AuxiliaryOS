# nohup status report

Date: 2026-08-03

## Scope

- Compared toolbox `nohup` with host coreutils help and exit statuses.
- Added `nohup -- COMMAND`.
- Rejects option-looking commands unless protected by `--`.
- Returns 125 for a missing command or a `nohup` setup failure.
- Preserves 126 for an unexecutable command and 127 for a missing command.
- Expanded help with redirection behavior and exit status meanings.

## Verification

- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `323 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- Regression coverage includes normal execution, `--`, a missing command,
  missing operands with and without `--`, and an invalid option.
- `git diff --check`
- Confirmed the worktree was clean after source commit `fd85817`.

The command receives all arguments following COMMAND unchanged, including any
later `--` operand.

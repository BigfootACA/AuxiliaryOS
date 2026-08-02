# clear option report

Date: 2026-08-03

## Scope

- Compared toolbox `clear` with the host ncurses command help.
- Added `-x` to preserve the terminal scrollback buffer.
- Default output now clears the display and scrollback using ANSI sequences.
- Added libc `getopt_long` parsing, option permutation, and `--`.
- Rejects unknown options and operands before writing any terminal sequence.
- Expanded help with the implemented `-x` behavior.

## Verification

- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `325 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- Tests compare exact default and `-x` byte sequences, exercise `--`, verify
  operand rejection is output-free, and check help.
- `git diff --check`
- Confirmed the worktree was clean after source commit `c68b181`.

## Host options not implemented

- `-T TERM` requires a terminfo database and capability parser, neither of which
  is present in this userspace.
- `-V` reports the ncurses package version and has no corresponding library in
  this build.

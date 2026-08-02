# which path option report

Date: 2026-08-03

## Scope

- Compared the toolbox applet with the host `which --help` interface.
- Added libc `getopt_long()` parsing with option permutation and `--` handling.
- Added `--skip-dot`, `--show-dot`, `--skip-tilde`, and `--show-tilde`.
- Expanded a default `.` PATH match to the absolute current directory.
- Preserved `-a` behavior and direct checking for commands containing `/`.
- Updated help without advertising unsupported behavior.
- Added focused tests for dot and HOME display, filtering, repeated matches,
  dash-leading command names, invalid options, option placement, and help.

## Verification

- `git diff --check`
- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `329 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- Confirmed the source worktree was clean after commit `59de04b`.

Two initial QEMU runs exposed test-fixture issues rather than applet failures:
one fixture hid `/bin/which` with its test PATH, and another depended on unrelated
`ln --` behavior. The fixtures were isolated before the successful full run.

# tee output error report

Date: 2026-08-03

## Scope

- Added `-p` and `--output-error[=MODE]`.
- Implemented `warn`, `warn-nopipe`, `exit`, and `exit-nopipe` modes.
- Uses `EPIPE` to identify broken pipes, avoiding the current VFS pipe-type
  metadata limitation.
- Ignores `SIGPIPE` only when an explicit output-error policy is selected.
- Checks failures from both `SIGINT` and `SIGPIPE` handler installation.
- Expanded help with the supported modes and option placement.

## Verification

- `make -j4 all`
- `make device.dtb QEMU_SMP=1`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `321 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- Regression tests cover `/dev/full` for warning and exit policies, `-p`,
  `exit-nopipe`, invalid modes, and the existing permutation/`--` cases.
- `git diff --check`
- Confirmed the worktree was clean after source commit `db895d4`.

## Deferred details

The default policy keeps the normal `SIGPIPE` behavior. Fully distinguishing
all exotic output objects beyond `EPIPE` is not possible with the current VFS
metadata, but the required pipe/non-pipe modes are covered by write errno.

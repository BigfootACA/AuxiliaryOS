# toolbox help output report

Date: 2026-08-03

## Scope

- Audited help output paths shared by every toolbox applet.
- Replaced unchecked `printf()`, `put()` and `puts()` calls with checked complete
  writes.
- Propagated allocation, partial-write and output-device failures.
- Made `toolbox --help` and `toolbox --list` check every output write.
- Standardized local applet help failures on status 1.
- Kept missing help metadata distinct from standard-output failures.

## Regression coverage

- `toolbox --help` redirected to `/dev/full`.
- `toolbox --list` redirected to `/dev/full`.
- `--help` for every installed toolbox applet redirected to `/dev/full`.
- Existing help content, symlink dispatch, moved `--help` and `--` behavior.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 353 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `664a1d3`.

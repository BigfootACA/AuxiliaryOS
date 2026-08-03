# cp file-mode report

Date: 2026-08-03

## Scope

- Compared new regular-file permissions with host GNU `cp`.
- Read the source mode from the opened input descriptor.
- Used the source permission bits when creating a new destination so the
  process umask is applied normally.
- Retained the existing destination mode when truncating an existing file.
- Applied the same creation mode after a forced destination replacement.

## Regression coverage

- Copying the executable `/bin/toolbox` to a new regular file.
- Exact comparison of source and destination octal modes.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 353 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `c638d2d`.

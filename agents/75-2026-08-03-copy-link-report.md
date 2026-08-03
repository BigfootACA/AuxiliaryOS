# cp symbolic-link replacement report

Date: 2026-08-03

## Scope

- Compared recursive symbolic-link replacement with host GNU `cp`.
- Replaced an existing non-directory destination with the copied link even
  without `-f`.
- Added entry-identity checks based on canonical parent directories and
  unfollowed final names.
- Prevented source deletion when source and destination spell the same entry
  through forms such as `./link` and `link`.
- Preserved dangling link contents without resolving their target.

## Regression coverage

- Replacing an existing regular file with a recursively copied symlink.
- Preserving the exact stored symlink target.
- Rejecting a source/destination alias while leaving the source link intact.
- Link tests run in an isolated child script.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 357 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `ec2dfbb`.

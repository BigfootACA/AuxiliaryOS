# cp device-node report

Date: 2026-08-03

## Scope

- Compared recursive special-file copying with host GNU `cp` semantics.
- Recreated character and block devices during `cp -R` instead of reading
  their contents into regular files.
- Preserved the source node type, permission bits and device number.
- Rejected recursive special types that the current kernel cannot recreate,
  preventing FIFO hangs and silent type conversion.
- Kept nonrecursive device copying as a content read.

## Regression coverage

- Recursive copy of a registered character device.
- Recursive copy of an unregistered block device.
- Exact file-type and major/minor-number comparison after each copy.
- Device tests run in an isolated child script to stay within shell limits.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 355 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `8f2621d`.

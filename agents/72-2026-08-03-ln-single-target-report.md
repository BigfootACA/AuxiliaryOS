# ln single-target report

Date: 2026-08-03

## Scope

- Compared the one-operand symbolic-link form with host GNU `ln`.
- Added `ln -s TARGET`, creating the link in the current directory.
- Derived the link name from the target base name while ignoring trailing
  slashes.
- Applied existing force behavior to the implicit destination.
- Documented the new invocation and naming rule in `ln --help`.

## Regression coverage

- A relative target with an implicit destination.
- A target ending in `/` with the trailing slash retained in link contents.
- Link-name derivation without the trailing slash.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: 353 passed, 0 failed.
- Userspace init exited with status 0 and the system powered off normally.
- The source and tests were committed as `b8c8d8c`.

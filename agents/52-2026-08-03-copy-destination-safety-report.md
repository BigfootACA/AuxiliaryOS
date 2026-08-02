# copy destination safety report

Date: 2026-08-03

## Scope

- Used a subagent audit to identify destructive `cp` and `mv` path aliases.
- Replaced the lexical `cp` same-file check with existing-path canonicalization
  before the destination is opened with `O_TRUNC`.
- Exported final-component canonicalization for destinations that do not yet
  exist.
- Rejected recursive copy destinations equal to or below the source directory.
- Rejected moves that would place a directory at or below itself.
- Canonicalization follows intermediate and final symbolic links, so a symlinked
  path into the source tree cannot bypass the checks.
- Added controlled `/tmp` tests and did not probe the root filesystem.

## Verification

- `git diff --check`
- `make -j4 all`
- ARM64 QEMU TCG, Cortex-A710, one CPU: `333 passed, 0 failed`
- QEMU powered off normally with no kernel panic.
- Verified that rejected same-file copies preserve both the source contents and
  destination symlink.
- Verified that a recursive copy to a separate sibling destination still works.
- Confirmed the source worktree was clean after commit `586f1a5`.

## Remaining Kernel Issue

The toolbox now blocks these unsafe `mv` operands, but the tmpfs rename
implementation still needs its own generic ancestor-loop rejection for callers
outside toolbox. That kernel change is outside this command batch.

# printf output report

Date: 2026-08-03

## Scope

- Used a subagent audit to identify silent output truncation and incorrect
  \c repetition.
- Replaced the fixed 256-byte conversion buffer with exact-size allocations
  based on snprintf() output lengths.
- Applied width and flags to %c, including the host-compatible NUL result for
  a missing %c argument.
- Preserved \c state across repeated FORMAT evaluations for both FORMAT and
  %b argument escapes.
- Checked every literal, escape, formatted, and shared echo output write.
- Added \" and host-compatible three-digit \OOO FORMAT escapes while retaining
  %b's \0OOO form.
- Updated help and focused regression coverage.
- Converted binary test fixtures from the old four-digit \0NNN FORMAT extension
  to the host-compatible three-digit \NNN notation.

## Verification

- git diff --check
- make -j4 all
- ARM64 QEMU TCG, Cortex-A710, one CPU: 335 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- Verified a 300-byte field, %c width and missing argument, FORMAT and %b stop
  behavior, octal escapes, --, help, and /dev/full failures.
- Confirmed the source worktree was clean after commit 22c3e5d.

The first retry exposed old binary fixtures that depended on non-host octal
semantics. Two later retries replaced shell-specific assertions with file
comparisons and invoked /bin/echo explicitly instead of the shell builtin.
The final full run passed after those fixture corrections.

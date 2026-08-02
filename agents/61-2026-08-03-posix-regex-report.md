# POSIX regex libc report

Date: 2026-08-03

## Scope

- Enabled the repository's TRE-derived POSIX regular-expression engine in the
  shared libc build.
- Added a public musl-compatible `regex.h` ABI for `regex_t`, `regmatch_t`,
  compile flags, execution flags and standard error codes.
- Exported `regcomp`, `regexec`, `regerror` and `regfree` from `libc.so`.
- Adapted the existing sources to the project's header ordering, visibility
  annotations and locale-free runtime.
- Added the POSIX `RE_DUP_MAX` and `CHARCLASS_NAME_MAX` limits.
- Replaced the unavailable general-purpose `qsort()` dependency with a local
  literal-range insertion sort used only while compiling negated brackets.

## Regression coverage

- BRE groups and back references.
- ERE character classes, intervals and submatch offsets.
- Case-insensitive matching and no-match status.
- `REG_NEWLINE` line anchors.
- `REG_NOTBOL` execution behavior.
- Invalid bracket syntax and `regerror()` output.

## Verification

- `git diff --check`
- In-tree `make -j4 all`
- Confirmed all four POSIX regex entry points in the dynamic `libc.so` symbol
  table.
- ARM64 QEMU TCG, Cortex-A710, one CPU: 351 passed, 0 failed
- QEMU powered off normally with no kernel panic.
- The libc implementation and tests were committed as `8ee425f`.

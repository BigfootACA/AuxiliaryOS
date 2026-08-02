# tac Fixed Separator Report

Date: 2026-08-03

## Scope

This round completed host-compatible fixed-string separator handling for the
toolbox `tac` applet.

## Changes

- Added `-s/--separator=STRING` with non-overlapping separator matching.
- Added `-b/--before` to attach each separator to the following record.
- Preserved the default behavior of attaching newline separators after each
  record.
- Accepted options before or after operands through libc `getopt_long` and
  honored `--` for dash-leading file names.
- Made an empty separator write the input unchanged, matching the host.
- Updated long-option mappings and help to advertise only implemented modes.
- Added focused tests for after and before modes, a trailing separator, an
  empty separator, options after an operand, standard input, and a dash-leading
  file name.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb QEMU_SMP=1` passed.
- A focused ARM64 TCG run passed the new separator test.
- The complete deterministic ARM64 TCG run completed with
  `ktest: 317 passed, 0 failed`.
- Userspace init exited with status 0 and PSCI powered the machine off.
- `tac.c` is 66 lines and every touched toolbox C file remains below 300
  lines.

## Remaining Work And Limits

- `-r/--regex` requires a complete POSIX basic regular-expression interface.
  TRE sources exist in the tree, but libc does not currently expose or build a
  usable `regex.h` API, so regex mode is not advertised.
- `tac` still holds each input in memory. Seekable files can later be processed
  in reverse blocks, while non-seekable input can use a secure temporary file.
- Toolbox applets do not yet expose a shared `--version` facility.

## Git State

The functional source and regression tests are committed as:

```text
31453b4 toolbox: add tac fixed separator modes
```

The commit subject is ASCII-only. Generated `commands.lst` and
`kernel.sym.cmd` files were not staged. No commit was pushed and no history
rewrite was required.

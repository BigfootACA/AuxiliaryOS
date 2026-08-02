# unlink Option Compatibility Report

Date: 2026-08-03

## Scope

This round completed toolbox `unlink` option termination and operand parsing
to match the supported host behavior.

## Changes

- Replaced the leading-only manual parser with libc `getopt_long` using an
  empty option set.
- Allowed the `--` terminator before or after the single FILE operand, matching
  host behavior for `unlink FILE --`.
- Preserved dash-leading file names after `--`.
- Rejected unknown short or long options regardless of their position.
- Rejected missing and extra operands before attempting to remove a file.
- Updated help to describe exactly one FILE and the supported `--` placement.
- Added focused tests that also verify rejected options and extra operands do
  not remove any target files.

## Verification

- `git diff --check` passed.
- `make -j4 all` passed for the in-tree ARM64 build.
- `make device.dtb QEMU_SMP=1` passed.
- The deterministic single-core ARM64 TCG QEMU run completed with
  `ktest: 315 passed, 0 failed`.
- Userspace init exited with status 0 and QEMU powered off normally.
- The focused unlink option and operand-validation test passed.
- Both touched toolbox C files remain below 300 lines.

## Git State

The functional source and regression tests are committed as:

```text
f4e81bd toolbox: complete unlink option parsing
```

The commit subject is ASCII-only. Generated `commands.lst` and
`kernel.sym.cmd` files were not staged, and no commit was pushed.

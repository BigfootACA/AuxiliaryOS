# seq Format Completion Report

Date: 2026-08-03

## Scope

This round completed the feasible host-compatible toolbox `seq` formatting
controls and option-placement behavior.

## Changes

- Added `-f/--format=FORMAT` for one floating-point conversion.
- Accepted `a`, `A`, `e`, `E`, `f`, `F`, `g`, and `G` conversions, standard
  flags, decimal width and precision, and literal `%%` sequences.
- Rejected unsafe or type-incompatible conversions, dynamic width and
  precision, missing conversions, and formats with multiple conversions.
- Rejected the host-incompatible combination of `--format` and
  `--equal-width`.
- Preserved negative numeric operands while accepting short and long options
  at arbitrary positions before `--`.
- Moved `seq` into its own 119-line source file and reduced `basic.c` to 257
  lines.
- Documented all implemented `seq` controls in `seq --help`.

## Regression Coverage

- Floating format flags, width, precision, and a literal percent sign.
- Uppercase `%F`, normalized to the target formatter's finite `%f` behavior.
- Negative ranges with an option after the operands.
- Long options between numeric operands.
- Negative operands after `--`.
- Rejection of an integer conversion and the format/equal-width conflict.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb QEMU_SMP=1` passed.
- Deterministic ARM64 TCG QEMU completed with `ktest: 309 passed, 0 failed`.
- Userspace init exited with status 0 and PSCI powered the virtual machine off.

## Remaining Limits

- Toolbox applets do not yet expose a shared `--version` facility.
- Locale-specific number formatting requires locale data that this libc does
  not provide.

## Git State

The functional source and regression test are committed as:

```text
a534479 toolbox: add seq floating point formats
```

The functional commit message is ASCII-only. The worktree was clean after the
commit. Generated `commands.lst` and `kernel.sym.cmd` were not staged. No
commit was pushed and no history rewrite was required.

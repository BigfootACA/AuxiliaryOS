# comm Standard Input Validation Report

Date: 2026-08-03

## Scope

This round aligned toolbox `comm` with the host rule that only one of its two
input operands may name standard input.

## Changes

- Reject `comm - -` with status 1 and a `comm: -` diagnostic instead of reading
  the same descriptor through two independently buffered readers.
- Document the single-standard-input restriction in `comm --help`.
- Move `comm` into its own source file and share only the buffered input reader
  with `cmp`. This keeps `compare.c` at 274 lines, `comm.c` at 163 lines, and
  the shared reader implementation at 31 lines without changing `cmp` behavior.

## Regression Coverage

The existing `comm` integration script now pipes data into `comm - -` and
checks both its failure status and diagnostic. The prior delimiter, total,
NUL-record, order-checking, option-placement, and `--` cases remain covered.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb QEMU_SMP=1` passed.
- ARM64 QEMU passed `comm options and standard-input validation match host
  behavior`.
- ARM64 QEMU completed with `ktest: 307 passed, 0 failed` and normal poweroff.

## Remaining Limits

- Comparisons are bytewise. Non-C `LC_COLLATE` behavior requires locale and
  collation data that this libc does not provide.
- The default order check is currently as strict as `--check-order`; GNU `comm`
  can defer the default diagnostic when every out-of-order line remains
  pairable. `--nocheck-order` disables checks as documented.
- Toolbox applets do not yet expose a shared `--version` facility.

## Git State

The functional source and regression test are committed as:

```text
8fef2a5 toolbox: reject duplicate comm standard input
```

The functional commit message is ASCII-only. The worktree was clean after the
functional commit. Generated `commands.lst` and `kernel.sym.cmd` were not
staged. No commit was pushed and no history rewrite was required.

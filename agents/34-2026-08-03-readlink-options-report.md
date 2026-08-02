# readlink Option Completion Report

Date: 2026-08-03

## Scope

This round completed the feasible host-compatible toolbox `readlink` target
and canonical path modes.

## Changes

- Added multiple operand handling.
- Added `-f/--canonicalize`, allowing only a missing final component.
- Added `-e/--canonicalize-existing`, requiring every component to exist.
- Added `-m/--canonicalize-missing`, allowing missing path components.
- Added `-q/--quiet`, `-s/--silent`, and `-v/--verbose` diagnostics controls.
- Added `-z/--zero` NUL delimiters and retained `-n/--no-newline`.
- Switched parsing to libc `getopt_long`, enabling arbitrary option placement
  and preserving `--` behavior.
- Added recursive symbolic-link resolution with relative and absolute targets,
  dot-component normalization, and a 40-link traversal limit.

## Regression Coverage

- Multiple stored link targets with newline, no delimiter, and NUL delimiters.
- Relative symbolic-link chains and canonical output.
- Missing final and intermediate components across all canonical modes.
- Quiet and verbose failure diagnostics.
- Options after operands and a dash-leading operand after `--`.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb` passed.
- ARM64 QEMU completed with `ktest: 307 passed, 0 failed` and normal poweroff.

## Git State

The functional source and regression test are committed as:

```text
7ffde3c toolbox: complete readlink canonical modes
```

The functional commit message is ASCII-only. The worktree was clean after the
commit. No commit was pushed and no history rewrite was required.

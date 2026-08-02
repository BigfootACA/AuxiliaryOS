# Directory Command Option Report

Date: 2026-08-03

## Scope

This round completed the feasible host-compatible `mkdir` and `rmdir` options
and fixed the libc option permutation behavior required by options after
operands.

## Changes

- Added `mkdir -v/--verbose` and chmod-style symbolic mode clauses.
- Made intermediate directories created by `mkdir -p` independent of the
  requested final-directory mode.
- Added `rmdir -v/--verbose` and
  `--ignore-fail-on-non-empty`.
- Switched both applets to libc `getopt_long`, preserving options after
  operands and `--` termination.
- Fixed `getopt_long` permutation of a required option argument after an
  operand. The option and its value now move together without consuming or
  hiding following flags.
- Moved directory applets out of the oversized `fs.c` and added a reusable
  file-mode parser for future mode-taking applets.

## Regression Coverage

- Symbolic `u=rwx,g=rx,o=` mode produces `0750`.
- `mkdir -p -m 700` creates intermediate and final directories with distinct
  expected modes.
- Verbose creation and removal diagnostics are emitted.
- Ignored nonempty removal succeeds without removing the directory.
- Parent removal, options after operands, and dash-leading operands after
  `--` are covered.
- A libc test verifies that a permuted option retains its separate argument
  and that later options remain visible.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb` passed.
- ARM64 QEMU completed with `ktest: 301 passed, 0 failed` and normal poweroff.

## Unavailable Host Features

`mkdir -Z` and `--context` were not added because the kernel has no SELinux or
SMACK security-context and extended-attribute facilities. They are not
advertised by command help.

## Git State

The functional source and regression test are committed as:

```text
c6f7351 toolbox: complete directory option handling
```

The functional commit message is ASCII-only. The worktree was clean after the
commit. No commit was pushed and no history rewrite was required.

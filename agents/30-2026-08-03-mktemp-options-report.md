# mktemp Option Completion Report

Date: 2026-08-03

## Scope

This round completed the feasible host-compatible `mktemp` template, suffix,
and temporary-directory behavior.

## Changes

- Added `--suffix=SUFFIX` with slash validation.
- Accepted three or more consecutive `X` characters and replaced the complete
  selected run instead of always replacing six trailing characters.
- Implemented the implicit suffix rule for templates such as `name.XXX.txt`.
- Distinguished deprecated `-t` single-component templates from
  `--tmpdir[=DIR]`, which may contain relative directory components.
- Rejected absolute templates used with `-p` or `--tmpdir`.
- Allowed options before or after the template while preserving `--` handling.
- Corrected the no-template default to `tmp.XXXXXXXXXX`.

## Regression Coverage

The userspace integration test covers short `X` runs, explicit and implicit
suffixes, directory creation, options after operands, relative `--tmpdir`
paths, invalid absolute and slash-containing arguments, and a dash-leading
template after `--`.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb` passed.
- ARM64 QEMU completed with `ktest: 298 passed, 0 failed` and normal poweroff.

## Git State

The functional source and regression test are committed as:

```text
fcb4766 toolbox: complete mktemp template handling
```

The functional commit message is ASCII-only. The worktree was clean after the
commit. No commit was pushed and no history rewrite was required.

# uniq Grouping Option Report

Date: 2026-08-03

## Scope

This round completed the host-compatible repeated-record and group-separator
features of toolbox `uniq`.

## Changes

- Added `-D` to output every record in duplicate groups.
- Added `--all-repeated[=METHOD]` with `none`, `prepend`, and `separate`.
- Added `--group[=METHOD]` with `separate`, `prepend`, `append`, and `both`.
- Switched parsing to libc `getopt_long`, enabling options after operands and
  preserving `--` behavior.
- Retained every original record in a group. This preserves spelling and case
  when comparison options such as `-i`, `-f`, `-s`, or `-w` make distinct raw
  records compare equal.
- Applied group separators to newline and NUL-delimited records.
- Rejected invalid methods and incompatible count/group selections.

## Regression Coverage

- Case-insensitive `-D` preserves each original input record.
- Prepending repeated groups matches host output.
- `--group=both` covers leading, inter-group, and trailing blank records.
- `-z --group=separate` emits NUL-delimited blank records.
- Options after the input, invalid methods, and a dash-leading input after
  `--` are covered.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb` passed.
- ARM64 QEMU completed with `ktest: 303 passed, 0 failed` and normal poweroff.

## Git State

The functional source and regression test are committed as:

```text
41fbe44 toolbox: add uniq repeated group modes
```

The functional commit message is ASCII-only. The worktree was clean after the
commit. No commit was pushed and no history rewrite was required.

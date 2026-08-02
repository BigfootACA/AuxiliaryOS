# wc and fold Character Mode Report

Date: 2026-08-03

## Scope

This round completed the feasible UTF-8 character and display-column modes
for toolbox `wc` and `fold`.

## Changes

- Added a strict UTF-8 decoder shared by toolbox text applets.
- Reused libc's Unicode width tables through an internal 32-bit entry point.
- Added `wc -m/--chars` and `wc -L/--max-line-length`.
- Counted Unicode whitespace as word separators and ignored malformed UTF-8
  bytes in the character count.
- Printed selected `wc` fields in host order: lines, words, characters, bytes,
  and maximum line width.
- Added `fold -c/--characters` and made the default display-column mode aware
  of wide and combining characters.
- Prevented byte, character, and display-column folding from splitting valid
  UTF-8 sequences.
- Accepted options at arbitrary positions and honored `--` for both applets.
- Updated long-option mappings and help for the new modes.
- Split `wc` from `text.c`; every affected toolbox source remains below 300
  lines.

## Regression Coverage

- Wide CJK, combining, supplementary-plane, malformed, tab, and Unicode
  whitespace input.
- `wc` character, byte, line, word, and maximum-width output ordering.
- `fold` character-count and display-column wrapping.
- Options after operands and dash-leading operands after `--`.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb QEMU_SMP=1` passed.
- Deterministic ARM64 TCG QEMU completed with `ktest: 311 passed, 0 failed`.
- Userspace init exited with status 0 and PSCI powered the virtual machine off.

## Remaining Limits

- `wc --files0-from` and `wc --total` have not been implemented yet.
- `wc --debug` describes GNU acceleration internals absent from this toolbox.
- Locale-selected encodings are unavailable; character modes use UTF-8.
- Toolbox applets do not yet expose a shared `--version` facility.

## Git State

The functional source and regression tests are committed as:

```text
5f62ac2 toolbox: add UTF-8 wc and fold modes
```

The functional commit message is ASCII-only. The worktree was clean after the
commit. Generated `commands.lst` and `kernel.sym.cmd` were not staged. No
commit was pushed and no history rewrite was required.

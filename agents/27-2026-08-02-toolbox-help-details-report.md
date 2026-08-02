# Toolbox Help Details Report

Date: 2026-08-02

## Scope

This round expanded the help for all 65 toolbox applets from a usage synopsis
and one-line summary into command-specific option and behavior documentation.
The immediate `ls --help` regression is fixed: every implemented short and
long option is listed, including output formats, classify modes, and width
selection.

## Implementation

- `toolbox_help` now stores usage, summary, option text, and behavioral notes.
- The 65-entry registry is split across `help-a.c`, `help-b.c`, and `help-c.c`
  so each source file remains below 300 lines.
- The common printer emits an `Options:` section, applet-specific details, the
  shared `--help` option, and optional notes.
- Help documents only behavior present in this tree. Compatibility no-ops and
  current limitations are identified explicitly, including `cat -u`, limited
  `cp -a`, byte-oriented `cut -c` and `wc -m`, `touch -a/-m`, and `ps -w`.
- Corrected synopses cover special forms such as `getty` individual options,
  `pstree [PID|root]`, historical `head`/`tail -NUM`, mode-dependent `tr`
  operands, and the unsupported clock-setting behavior of `date -s`.

## Subagent Audit

Three subagents independently audited the implementation and its long-option
mappings. Their results were merged into these disjoint help-table sections:

- `toolbox_help_audit_a`: `arch` through `getty`
- `toolbox_help_audit_b`: `grep` through `ps`
- `toolbox_help_audit_c`: `pstree` through `yes`

The merged registry was checked against `user/toolbox/main.c`: both sides have
exactly 65 entries in the same order, with no duplicates. Every long option in
`user/toolbox/longopts.c` appears in the help tables.

## Regression Coverage

The existing integration test still invokes `--help` through every installed
toolbox symlink. It now additionally checks that `ls --help` contains the
`Options:` section and descriptions for `-1`, `-a`, `-A`, `-d`, `-F`, `-w`,
`--width`, `--format`, and `--help`.

## Verification

- `git diff --check` passed.
- ARM64 clean in-tree `make -j4 all` passed.
- ARM64 `make device.dtb` passed.
- ARM64 QEMU passed the toolbox help regression and completed with
  `ktest: 278 passed, 0 failed`, followed by normal poweroff.
- ARM32 clean in-tree `make ARCH=arm -j4 all` passed, with the existing
  toolchain wchar-size linker warnings.
- ARM32 `make ARCH=arm device.dtb` passed.
- ARM32 QEMU passed `every toolbox applet provides consistent help` before
  reaching the previously documented post-SIGSEGV signal/sleep stall and the
  outer timeout.
- ARM32 reproduced only the two known earlier failures in the directory
  listing and extended-toolbox output checks before the new help test passed.

## Git State

The functional source and regression test are committed as:

```text
090830b toolbox: document supported applet options
```

The worktree was clean immediately after that commit. The generated
`commands.lst` and `kernel.sym.cmd` files remain ignored and untracked. No
history rewrite was needed, and no commit was pushed.

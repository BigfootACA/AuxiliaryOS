# Unavailable Help Text Cleanup Report

Date: 2026-08-02

## Scope

This round removed descriptions of unavailable or ineffective functionality
from all ktools and toolbox applet help output. Help continues to describe
implemented defaults, argument formats, supported values, and exit behavior.

## Changes

- Removed the unavailable-feature footer and ineffective `-k`/`-b` entries
  from `lspci --help`.
- Limited `pcilmr --help` to link scanning and capability display.
- Removed JFFS2, clean-marker, unlock, and UBI entries from MTD help.
- Removed compatibility-only or ineffective toolbox options from the displayed
  synopses and option tables, including `cat -u`, `cut -n`, `date -s`,
  `getty -L/-h`, `grep -G`, `login -p`, `ps -w`, `pwd -L/-P`,
  `touch -a/-m`, and `wc -m`.
- Removed trailing statements about unsupported hard links, FIFO nodes,
  canonicalization, relative truncate sizes, metadata preservation, clock
  setting, and other implementation gaps.
- Runtime error handling for explicitly requested unavailable operations was
  left unchanged; this change is limited to help presentation.

## Regression Coverage

The ktools and toolbox help loops now reject help output containing any of:

```text
unavailable
not available
unsupported
not supported
not implemented
no effect
no-op
compatibility
currently
this build
```

The checks cover all 30 ktools applets and all 65 toolbox applets through their
installed command links.

## Verification

- `git diff --check` passed.
- The toolbox registry and help registry still contain the same 65 entries in
  the same order.
- ARM64 clean in-tree `make -j4 all` and `make device.dtb` passed.
- ARM64 QEMU passed both help suites and completed with
  `ktest: 278 passed, 0 failed`, followed by normal poweroff.
- ARM32 clean in-tree `make ARCH=arm -j4 all` and
  `make ARCH=arm device.dtb` passed, with the existing toolchain wchar-size
  linker warnings.
- ARM32 QEMU passed both help suites before reaching the previously documented
  post-SIGSEGV stall and the outer timeout. The two known earlier ARM32
  directory-listing and extended-toolbox failures were unchanged.

## Git State

The source and regression test are committed as:

```text
0458ceb tools: omit unavailable features from help
```

The worktree was clean immediately after the functional commit. Generated
`commands.lst` and `kernel.sym.cmd` remain ignored and untracked. No history
rewrite was needed, and no commit was pushed.

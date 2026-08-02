# ls Help and Option Handling Report

Date: 2026-08-03

## Scope

This round completed the detailed `ls --help` output for the behavior supported
by the toolbox implementation and fixed the option-processing issues found
while checking that documentation against the host command.

## Changes

- Replaced the private leading-option parser with libc `getopt_long`, so short
  and long options may appear before or after file operands and `--` still
  terminates option processing.
- Documented every supported option, accepted `WHEN` and `FORMAT` value, file
  type indicator, width source, operand-order rule, and exit status.
- Corrected `--width=0` to mean unlimited output width.
- Added the standard `=` classify suffix for sockets.
- Kept unsupported GNU extensions out of help rather than advertising behavior
  that the current kernel or libc cannot provide.

## Subagent Review

`toolbox_help_audit_b` independently compared the current source and help with
the host `ls --help`. It confirmed the option permutation, zero-width, and
socket suffix defects and identified kernel metadata limits that prevent a
truthful implementation of inode, owner/group, and timestamp-related output.

## Regression Coverage

- The shell/toolbox integration test now passes `-1` after a directory operand.
- `ls -C --width=0` is checked for a single unlimited-width row.
- The help test checks the zero-width rule, arbitrary option placement, and
  documented exit status in addition to the existing option list checks.

## Verification

- `git diff --check` passed.
- In-tree ARM64 `make -j4 all` passed.
- `make device.dtb QEMU_SMP=1` passed.
- The first focused QEMU run reached and passed the new `ls` behavior checks,
  then hit the old 90-second outer limit while running the toolbox help suite.
- A second focused QEMU run with a 180-second outer limit completed with
  `ktest: 298 passed, 0 failed` and normal poweroff.

## Git State

The functional source and regression test are committed as:

```text
7ed0690 toolbox: fix ls option and width handling
```

The functional commit message is ASCII-only. The worktree was clean after the
commit. No commit was pushed and no history rewrite was required.

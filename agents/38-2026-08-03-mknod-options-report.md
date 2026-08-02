# mknod Option Compatibility Report

Date: 2026-08-03

## Scope

This round completed the host-compatible option, mode, and device-number
parsing available to the toolbox `mknod` applet.

## Changes

- Replaced the leading-only private parser with libc `getopt_long`, allowing
  `-m` and `--mode` before or after operands while preserving `--` handling.
- Routed numeric and chmod-style symbolic permissions through
  `parse_file_mode()` with the device-node default of `0666`.
- Parsed MAJOR and MINOR with C-style base detection: `0x` or `0X` for
  hexadecimal, a leading zero for octal, and decimal otherwise.
- Retained the `makedev()` major/minor round-trip check for values that cannot
  be represented by the Linux-compatible device-number encoding.
- Updated help to document only the supported block and character node types,
  permission syntax, numeric bases, option placement, and default mode.
- Corrected the old test that treated `08` and `09` as decimal, then added a
  focused regression test for hexadecimal and octal device values, symbolic
  modes, option permutation, `--`, invalid octal, invalid modes, and help.

## Verification

- `git diff --check` passed.
- `make -j4 all` passed for the ARM64 build.
- `make device.dtb QEMU_SMP=1` passed.
- The first QEMU run exposed a test-only issue: the shell `[` implementation
  did not reliably identify the dash-leading character node. The assertion was
  changed to compare `stat -c '%F'` output.
- The second ARM64 TCG QEMU run completed with `ktest: 313 passed, 0 failed`,
  userspace init exited with status 0, and the machine powered off normally.
- Both touched toolbox C files remain below 300 lines.

## Remaining Kernel Limit

FIFO type `p` is still unavailable because the kernel `mknodat` path and VFS
currently accept only character and block device nodes. It is intentionally
not advertised in applet help. SELinux and SMACK options are also not
advertised.

## Git State

The functional source and regression tests are committed as:

```text
9bd063d toolbox: complete mknod option parsing
```

The commit subject is ASCII-only. No generated command-list or kernel-symbol
files were staged, and no commit was pushed.

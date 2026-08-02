# Toolbox Help Coverage Report

Date: 2026-08-02

## Scope

This round added `--help` support to all 65 applets registered by the toolbox
multicall executable, including `ls`, `[`, `yes`, and `/sbin/getty`.

The dispatcher handles help before entering an applet implementation. This
avoids command side effects and non-terminating behavior while keeping direct
symlink invocation and multicall invocation consistent. The supported forms
are:

```text
APPLET --help
toolbox APPLET --help
toolbox --help APPLET
toolbox --help
```

An applet-level `--help` is recognized at any argument position before `--`.
An argument named `--help` after `--` remains an operand.

## Implementation

- `user/toolbox/help.c` contains a distinct usage synopsis and summary for
  every registered applet.
- `user/toolbox/main.c` now shares applet lookup and dispatch, provides
  top-level help, and intercepts applet help before normal option handling.
- The help registry and applet registry were compared structurally: both have
  exactly 65 unique entries in the same order, with no missing or extra names.
- A subagent independently audited the registry and the advertised syntax.
  Its findings corrected inaccurate synopses for `cmp`, `cut`, `echo`, `grep`,
  `killall`, `ln`, `ls`, `mknod`, `strings`, `tr`, `uname`, and `uptime`.

## Regression Coverage

The new `test_toolbox_help()` integration test checks that:

- the exact `toolbox --list` output contains every applet once and in registry
  order;
- every expected toolbox symlink exists and targets `toolbox`;
- all 65 symlink-derived commands accept `--help`, exit successfully, and
  print their own `Usage:` line;
- symlink, direct multicall, and top-level help dispatch produce identical
  output for the shared dispatcher path;
- help is accepted after an operand but is not interpreted after `--`.

The test uses a separate shell child so its argument remains below the
kernel's 4096-byte `execve` argument limit. The final version keeps per-applet
help execution exhaustive while avoiding redundant process creation for
shared dispatcher checks.

## Verification

- `git diff --check` passed.
- A clean in-tree ARM64 `make -j4 all` and `make device.dtb` passed.
- ARM64 QEMU completed with `ktest: 321 passed, 0 failed` and normal PSCI
  poweroff.
- A clean in-tree ARM32 `make ARCH=arm -j4 all` and
  `make ARCH=arm device.dtb` passed.
- ARM32 QEMU passed `every toolbox applet provides consistent help` before
  reaching the previously documented later ARM32 signal/sleep issue.
- ARM32 reproduced only the known `getdents64` listing and extended-toolbox
  output baseline failures before the new help test passed.

The functional change is commit `01b1640 toolbox: add help for every applet`.
The worktree was clean immediately after that commit. Generated
`commands.lst` and `kernel.sym.cmd` remained ignored and were not committed.
No commit was pushed.

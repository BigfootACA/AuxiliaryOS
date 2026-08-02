# Ktools Applet Help Report

Date: 2026-08-02

## Outcome

Every applet in the ktools registry has a verified `--help` path. The top-level
`ktools --help` output now lists all 30 applets, and
`ktools --help APPLET` forwards directly to the selected applet's help handler.
The existing `ktools APPLET --help` and symlink forms remain supported.

## Implementation

- Added a shared applet lookup and dispatch path in `user/ktools/main.c`.
- Expanded top-level help with global options and the complete applet list.
- Added `ktools -h APPLET` and `ktools --help APPLET` dispatch.
- Kept unknown applet handling at exit status 127.

The implementation and regression coverage were committed together as:

```text
1a2a7bc ktools: expose help for every applet
```

## Regression Coverage

The ktools integration test now checks every registered applet for:

- a nonempty successful `APPLET --help` result;
- the applet name in its help output;
- identical output from the symlink and `ktools APPLET --help` forms;
- identical output from `ktools --help APPLET`;
- identical output when `--help` follows an ignored operand;
- preservation of `--`, where a following `--help` remains an operand.

The top-level help is also checked for every registered applet name. The shell
test argument is 2203 bytes, below the kernel's 4096-byte exec argument limit.

## Verification

- `git diff --check` passed.
- ARM64 `make -j4 all` and `make device.dtb` passed.
- ARM64 QEMU completed with `ktest: 319 passed, 0 failed` and powered off.
- Clean in-tree ARM32 `make ARCH=arm -j4 all` and DTB generation passed.
- ARM32 QEMU passed the complete ktools multicall and help integration test.
- The later ARM32 `getdents64`, extended-toolbox, and signal/sleep issues are
  the previously documented baseline and are unrelated to this change.

The functional commit was followed by a clean-worktree check. No commit was
pushed.

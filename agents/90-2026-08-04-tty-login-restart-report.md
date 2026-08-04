# TTY login restart fix report

Date: 2026-08-04

## Outcome

The console no longer hangs when an empty login causes getty to restart and
the user enters `root` at the replacement prompt. Repeated successful login,
shell exit, and login cycles now work on both ARM64 and ARM32.

## Root cause

`TIOCSCTTY` only initialized the TTY foreground process group when it was
zero. The first getty became a session leader and installed its process group,
but exiting after an empty user name left that stale group attached to the
console. The replacement getty could not replace it. Its first `read()` was
therefore classified as a background TTY read, which delivered `SIGTTIN` and
stopped the process indefinitely.

## Implementation

- Each TTY now records its controlling session as well as its foreground
  process group.
- `TIOCSCTTY` requires a session leader, installs both identifiers, rejects an
  ordinary attempt to steal a live session, and accepts the explicit force
  argument used by Linux-compatible callers.
- TTY ports are registered in a protected global list so session cleanup can
  reach every controlling terminal.
- When a session leader exits, scheduler teardown releases its controlling
  TTY state and discards input left by the old session.
- The userspace regression suite creates two consecutive short-lived sessions;
  each must acquire `/dev/console` and observe its own process group through
  `TIOCGPGRP`.

## Verification

All builds used the repository output directory. No separate build directory
was created.

- ARM64 build: `make -j4 all`
- ARM64 KVM interactive regression:
  - submit an empty first login
  - enter `root` at the second prompt and reach the shell
  - exit the shell, enter `root` at the third prompt, and reach the shell again
- ARM32 clean build: `make clean`, then `make ARCH=arm -j4 all`
- ARM32 TCG interactive regression: submit an empty first login, then enter
  `root` at the replacement prompt and reach the shell
- Final KVM matrix:
  `QEMU_ACCEL=kvm QEMU_CPU=host utils/run-tests.sh -q -k -j 4`
- Final result: `PASS: 86 checks, 0 failures`
- Userspace result: `ktest: 588 passed, 0 failed`
- The new assertion passed as
  `a replacement login session reacquires the controlling tty`

The retained final logs are under `/tmp/kernel-tests.ekuihC`.

## Commit

- `82a4f3c tty: release controlling session on leader exit`

No changes were pushed. `commands.lst` and `kernel.sym.cmd` remain ignored
build products and were not added to the commit.

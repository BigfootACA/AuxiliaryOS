# USBFS HID Linux ABI Report

Date: 2026-08-02

## Scope

This round fixed the usbfs driver-disconnect path required by `usbhid-dump`
and removed the applet's single-endpoint streaming bottleneck. The ABI and
behavior were checked against Linux mainline files under `/mnt/linux-mainline`:

- `include/uapi/linux/usbdevice_fs.h`
- `drivers/usb/core/devio.c`
- `drivers/usb/core/driver.c`

Only USB kernel files, USB ktools files, the ktools build list, and this report
were changed by this round.

## Linux ABI Changes

- The existing `usbdevfs` UAPI now has compile-time checks for the 264-byte
  `usbdevfs_disconnect_claim` layout and the exact Linux ioctl encodings for
  `USBDEVFS_IOCTL`, `USBDEVFS_DISCONNECT`, `USBDEVFS_CONNECT`, and
  `USBDEVFS_DISCONNECT_CLAIM` on ARM32 and ARM64.
- The USB core can synchronously disconnect one interface driver while leaving
  the driver registered, or atomically reserve an interface for usbfs while
  disconnecting its current driver.
- `USBDEVFS_DISCONNECT_CLAIM` implements Linux's `IF_DRIVER` and
  `EXCEPT_DRIVER` name conditions and error behavior.
- The nested `USBDEVFS_IOCTL` wrapper implements Linux's interface-level
  `USBDEVFS_DISCONNECT` and `USBDEVFS_CONNECT` operations. A successful connect
  returns 1 when a driver binds and 0 when no driver matches.
- Releasing a usbfs claim does not implicitly bind a kernel driver. This follows
  Linux's usbfs ownership model; userspace explicitly requests `CONNECT` when
  it detached a driver.

## HID Applet Changes

- Descriptor and stream access first checks whether a kernel driver is bound,
  uses `USBDEVFS_DISCONNECT_CLAIM`, releases the interface afterward, and calls
  `USBDEVFS_CONNECT` only when a driver was originally present.
- HID parsing is limited to the active configuration selected by
  `GET_CONFIGURATION`, with the first configuration as a compatibility
  fallback when that request is unavailable.
- Stream endpoints are collected before transfer processing. Every matching
  interface is claimed once, and all interrupt-IN endpoints are serviced in a
  round-robin loop instead of blocking forever on the first endpoint.
- Each synchronous transfer uses at most a 100 ms scheduling slice. The
  user-visible timeout remains an accumulated per-endpoint inactivity timeout,
  and timeout zero remains infinite. Interfaces are released and restored as
  soon as all of their endpoints stop.
- The stream implementation was split into `usbhid-stream.c`; both resulting
  sources remain below the repository's 300-line source limit.

## Self-Test Coverage

The USB kernel self-test now checks:

- driver-name match and exclusion conditions;
- atomic disconnect-and-claim behavior;
- refusal to reconnect a claimed interface;
- release without an implicit rebind;
- explicit reconnect with Linux's positive bind result;
- legacy nested disconnect and its `ENODATA` result when no driver is bound;
- final driver probe/disconnect counts across configuration replacement and
  device teardown.

## Verification

- `git diff --check` passed for every touched file.
- Strict repository-equivalent `-fsyntax-only` compilation passed for
  `core.c`, `devio.c`, `selftest.c`, `usbhid-dump.c`, and
  `usbhid-stream.c` with `aarch64-linux-gnu-gcc`.
- The same strict focused compilation passed with `arm-none-eabi-gcc`, which
  also validates the ARM32 UAPI ioctl assertions.
- No object-producing full-tree build or QEMU boot was run because concurrent
  agents are modifying the shared source and build tree. The parent agent owns
  the centralized build, runtime USB self-test, clean-worktree check, and
  functional commits.

No commit was created by this subagent.

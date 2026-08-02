# USB Ktools CLI Compatibility Report

Date: 2026-08-02

## Scope

This round migrated the USB applets from manual argument loops to the shared
`getopt_long()` ABI and compared their command-line behavior with the installed
usbutils commands. Linux usbfs definitions and behavior were also checked
against `/mnt/linux-mainline/include/uapi/linux/usbdevice_fs.h` and
`/mnt/linux-mainline/drivers/usb/core/devio.c`.

No commit was created by this subagent. The parent agent owns the shared
worktree cleanup, functional commits, and final runtime build.

## Implemented Behavior

- `lsusb`, `usbhid-dump`, `usb-devices`, and `usbreset` now use
  `<getopt.h>` and `getopt_long()`, reset parser state for multicall use, accept
  GNU option permutation, and honor `--`.
- `lsusb -D` implies descriptor verbosity outside tree mode. Filtered scans
  return failure when nothing matches.
- `lsusb -s` accepts Linux usbutils wildcard forms including `:`, while
  `lsusb -d` requires the documented colon and accepts either side as a
  wildcard (`ffff:`, `:0003`, and `:`).
- Tree mode ignores `-s`, `-d`, and `-D`, like host usbutils. Repeated `-v`
  enables ID, path, and product detail levels, and the tree emits one line per
  active-configuration altsetting-zero interface with its bound driver.
- `usbhid-dump` supports all installed aliases and clustered short forms. A
  colon in an address or model requires a right-hand component, matching the
  host parser.
- `usbreset` accepts one to four hexadecimal digits on each side of a VID:PID
  selector and retains the project's successful help/version extensions.
- `usb-devices` keeps the project's standalone help/version extensions and
  rejects other operands. The installed shell script instead ignores every
  argument; this is an intentional documented difference required by the
  ktools integration tests.
- USB descriptor helpers were split into `usb-descriptors.c`, and tree output
  into `usb-tree.c`. Every affected USB source is now below the repository's
  300-line limit. Active-configuration selection is shared by `usb-devices`,
  `lsusb -t`, and `usbhid-dump`.

## Linux ABI Audit

The native ARM32 and ARM64 layouts and ioctl values used by these applets match
Linux mainline. Existing assertions cover `USBDEVFS_CONTROL`,
`USBDEVFS_BULK`, `USBDEVFS_IOCTL`, `USBDEVFS_RESET`, disconnect/connect,
disconnect-and-claim, speed, and the primary structure sizes. No relevant
native ABI mismatch was found.

Mixed ARM32 userspace on an ARM64 kernel is not implemented; native ARM32 is
the supported compatibility target.

## Files

```text
user/ktools/Makefile
user/ktools/usb-common.c
user/ktools/usb-common.h
user/ktools/usb-descriptors.c
user/ktools/usb-tree.c
user/ktools/usb-lsusb.c
user/ktools/usb-devices.c
user/ktools/usbhid-dump.c
user/ktools/usbhid-dump.h
user/ktools/usbhid-stream.c
user/ktools/usbreset.c
agents/23-2026-08-02-usb-ktools-cli-report.md
```

## Verification

- Strict repository-equivalent `-fsyntax-only` compilation passed for all
  affected USB sources with `aarch64-linux-gnu-gcc`.
- The same strict compilation passed with `arm-none-eabi-gcc`.
- `user/libc/getopt.c` separately passed strict ARM64 and ARM32 syntax checks.
- `git diff --check` passed for the shared worktree and for the USB-only file
  set.
- Host behavior was exercised for GNU permutation, `--`, wildcard selectors,
  tree verbosity levels, unsupported long aliases, and filtered exit status.
- No final link or QEMU run was started because the parent requested immediate
  handoff while other agents are actively editing the shared userspace files.

## Remaining Integration Issue

The concurrently added `user/libc/getopt.c` still advances `optind` beyond
`argc` when a required short-option argument is missing. With an operand before
the option, the permutation wrapper can move the null argv sentinel into the
argument list. Before committing the libc parser, fix that path and add a test
equivalent to:

```c
char*argv[]={"prog","operand","-a",NULL};
optind=0;
getopt_long(3,argv,"a:",NULL,NULL);
```

`usb-devices` cannot query an interface's active alternate setting without
claiming and potentially detaching its kernel driver through the current
usbfs policy, so it conservatively emits altsetting zero. Parent device number,
sibling count, and hub child count also remain unavailable in the current
single-device scan callback.

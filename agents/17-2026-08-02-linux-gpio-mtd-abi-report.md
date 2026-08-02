# Linux GPIO and MTD ABI compatibility report

Date: 2026-08-02

## Scope

This round audited and extended the GPIO and MTD character-device ABIs against
the Linux mainline tree at `/mnt/linux-mainline`. The implementation work is
kept in the shared worktree for the parent agent to split into English-language
commits after the other subsystem changes settle.

Primary Linux references:

- `include/uapi/linux/gpio.h`
- `drivers/gpio/gpiolib-cdev.c`
- `drivers/gpio/gpiolib.c`
- `drivers/gpio/gpio-pl061.c`
- `include/uapi/mtd/mtd-abi.h`
- `drivers/mtd/mtdchar.c`
- `drivers/mtd/mtdcore.c`
- `drivers/mtd/mtdpart.c`

## GPIO changes

- Added the Linux GPIO v1 and v2 UAPI structures, flags, event records and
  ioctl numbers, with ARM32/ARM64 layout assertions.
- Added gpiochip character devices, v1 handles/events, v2 requests, line-info
  watches, event queues and per-line configuration handling.
- Matched Linux validation for reserved fields, duplicate offsets, unsupported
  HTE clocks, debounce constraints, unknown attributes and ABI-version mixing.
- Made an idle nonblocking gpiochip watch read return `EAGAIN`.
- Made line-info always expose one direction: an unknown internal direction is
  reported as input, matching Linux's `IS_OUT ? OUTPUT : INPUT` rule.
- Made `SET_VALUES` validate every selected line before touching hardware. A
  mask containing an input now returns `EPERM` without partially modifying an
  earlier output on the same request.
- Repeated the PL061 DATA write after changing DIR to output, matching Linux and
  fixing initial-high readback on QEMU.
- Removed temporary GPIO diagnostic output from `ktest`.
- Added user ABI tests, including mixed-direction atomic rejection, read-only
  request fds, v1/v2 ioctl separation, watch ordering and error precedence.

## MTD changes

- Added the complete public Linux MTD ABI used by mainline, including 32/64-bit
  OOB requests, generic read/write requests, ECC/OTP structures, legacy layouts,
  file modes, flags and all current ioctl numbers.
- Added ARM32/ARM64 structure-size, offset and ioctl-value assertions.
- Added per-open MTD state and `/dev/mtdXro` nodes with Linux major/minor
  numbering (`90`, minors `2X` and `2X+1`).
- Matched Linux open, seek, read/write boundary, dangerous-ioctl permission,
  read-only-minor error priority, file-mode, ECC-stat, bad-block and unsupported
  NOR OOB/OTP/lock behavior.
- Added `BLKPG` add/delete and `BLKRRPART`; deleting a partition is allowed from
  any MTD node for its direct children, while adding through a partition node is
  rejected as Linux does.
- Matched dynamic partition overlap, end truncation and erase-boundary behavior:
  overlap is allowed and an unaligned partition is forced read-only.
- Added MTD selftests for ioctl results, invalid user pointers, read-only nodes,
  seek limits, file modes, partition operations and W25Q behavior.

## Verification completed

Before the final small GPIO/MTD audit fixes in this round:

- ARM64 QEMU `ktest`: `262 passed, 0 failed` for the GPIO-enabled image.
- ARM32 strict compilation completed successfully.
- ARM32 `make ARCH=arm -j4 all` completed successfully.
- ARM32 QEMU `driver_selftest`: MTD selftest passed.
- ARM32 QEMU W25Q tests: `22 passed, 0 failed`.
- ARM32 `ktools.elf` linked successfully.
- `git diff --check` passes for all GPIO and MTD-owned files.
- No temporary `GPIO DEBUG` or GPIO read diagnostic remains.

The last incremental fixes (mixed-direction prevalidation, unknown-direction
line-info fallback, MTD open error priority, nested partition-delete ioctl
parity, and their `ktest` coverage) were not rebuilt in isolation because
USB/PCI/I2C files were being edited concurrently in the shared source tree. The
parent agent will run the centralized clean ARM64/ARM32 builds and QEMU
regression after all edits settle.

## Known boundaries

- GPIO edge detection and debounce currently use a 1 ms polling worker rather
  than hardware IRQ and stable-period debounce. Pulses shorter than the polling
  interval can be missed.
- GPIO chip removal still returns `EBUSY` while fds or requests are live; Linux
  allows the device to disappear and makes surviving fds return `ENODEV`.
- The current fd layer does not yet model every Linux detail such as noop
  `llseek`, delayed fd publication and lazy event-worker creation.
- The kernel has no capability model, so Linux's `CAP_SYS_ADMIN` check for
  `BLKPG` cannot currently be represented.
- Linux registers a disabled zero-sized partition for some explicitly
  out-of-range dynamic partition definitions to preserve ordering. This MTD
  core still returns `EINVAL` because it does not permit zero-sized devices.
- NOR/RAM backends have no OOB, OTP, locking or ECC engines. Their related
  ioctls therefore return Linux-compatible `EOPNOTSUPP`/`EINVAL`; implementing
  those facilities requires a backend that advertises them.

## Commit handoff

No commit was created by this subagent. Suggested functional split:

1. `gpio: add Linux-compatible character device ABI`
2. `mtd: add Linux-compatible character device ioctls`
3. `test: cover GPIO and MTD userspace ABIs`

Generated `commands.lst` and `kernel.sym.cmd` currently reflect the last ARM32
build and should be regenerated by the final centralized build before commits.

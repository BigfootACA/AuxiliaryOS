# Ktools Linux ABI final report

Date: 2026-08-02

## Scope

This round completes the Linux-compatible kernel ABIs and the `ktools`
multicall binary needed for selected commands from usbutils, pciutils,
i2c-tools, mtd-utils, gpio-utils, and libgpiod.

The implementation provides 30 applets:

```text
eeprog flash_erase flash_eraseall flashcp
gpio-event-mon gpio-hammer gpio-watch
gpiodetect gpioget gpioinfo gpiomon gpionotify gpioset
i2cdetect i2cdump i2cget i2cset i2ctransfer
lsgpio lsmtd lspci lsusb
mtd_debug mtdinfo mtdpart pcilmr setpci
usb-devices usbhid-dump usbreset
```

The commands are linked into one `ktools.elf` and installed through `/bin`
symlinks. Python scripts, FTL, JFFS2, UBI, mkfs, fsck, NAND, and OTP tools
were intentionally omitted because their runtime facilities are unavailable
or they were excluded by the task.

## Linux ABI work

- Added Linux GPIO character-device ABI v1/v2, including chip, line,
  request, event, watch, and reconfiguration operations.
- Added Linux MTD character-device ioctls and partition operations.
- Added the Linux `/proc/bus/pci` enumeration and configuration interface.
- Added the Linux usbfs UAPI, transfer, claim, disconnect, reconnect, and
  driver detach/restore behavior used by USB utilities.
- Matched Linux VirtIO-I2C SMBus capability reporting, block-write behavior,
  and PEC generation/checking. Unsupported `I2C_M_RECV_LEN` operations remain
  unadvertised, matching Linux mainline VirtIO-I2C.
- Added nested devtmpfs paths for Linux-style USB device nodes and `pause()`
  for long-running userspace tools.

The ABI definitions and behavior were audited against `/mnt/linux-mainline`.
Detailed subsystem notes are in reports 16 through 21.

## Split commits

```text
911866d fs: support nested devtmpfs device paths
606d006 libc: implement pause
af64be5 i2c: match Linux VirtIO SMBus emulation
340de86 gpio: add Linux character device ABI
46ab589 tests: cover Linux GPIO character devices
cbd7a06 mtd: add Linux character device ABI
58d4f23 tests: cover Linux MTD character devices
b2274e0 pci: expose the Linux proc bus interface
b09cb86 tests: cover the Linux PCI proc bus ABI
8c35fcf usb: expose the Linux usbfs device ABI
9dd01c1 tests: cover the Linux usbfs device ABI
15dd9d4 ktools: add I2C utilities
5ec42f8 ktools: add MTD utilities
a11f246 ktools: add GPIO utilities
79aafe7 ktools: add PCI utilities
941c140 ktools: add USB utilities
0a71ec3 ktools: install applet links and integration tests
```

Each applet subsystem commit includes its Makefile objects, declarations,
and multicall dispatch entries. Each command group therefore compiles and
links at its own commit boundary instead of being enabled only by one final
large integration commit.

## Verification

ARM64 fresh in-tree build passed:

```text
make clean
make -j4 all
make device.dtb
```

ARM64 focused QEMU results:

```text
USB self test: 67 passed, 0 failed
VirtIO auxiliary self test: 37 passed, 0 failed
ktest: 310 passed, 0 failed
ktools multicall/link/help/setpci integration: passed
Powering off reached
```

Log: `/tmp/test1-arm64-ktools-final.log`

ARM32 in-tree build passed without an external output directory:

```text
make clean
make ARCH=arm -j4 all
make ARCH=arm device.dtb
```

ARM32 focused QEMU results before the known unrelated later ARM32 test issue:

```text
GPIO/pinctrl self test: 13 passed, 0 failed
USB self test: 67 passed, 0 failed
VirtIO auxiliary self test: 37 passed, 0 failed
Linux GPIO character-device ABI userspace checks: passed
ktools multicall/link/help/setpci integration: passed
```

The ARM32 run was stopped by the 60-second harness timeout after reaching the
pre-existing toolbox failure and later signal tests. It showed no relevant
failure and no kernel panic. Log: `/tmp/test1-arm32-ktools-final.log`.

Each I2C, MTD, GPIO, PCI, and USB applet commit was also force-compiled and
linked as ARM32 `user/ktools.elf`. All five focused builds passed. The only
messages were the existing toolchain warnings about libgcc using 4-byte
`wchar_t` while this target uses 2-byte `wchar_t`.

`git diff --check` passed. The split HEAD matches all tracked content and all
48 new source blobs in safety stash
`648ce1ecf6d0f2e6234d3f2ba1559f81c18454ca` exactly.

## Repository handling

- A named safety stash was created and verified before commit partitioning.
- The worktree was made clean and checked after every functional commit.
- All new commit subjects are ASCII English.
- Git history was not rewritten in this round.
- No commits were pushed.

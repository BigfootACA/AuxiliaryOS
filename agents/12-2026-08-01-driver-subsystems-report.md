# Driver subsystem completion report

Date: 2026-08-01

## Outcome

Completed the requested SPI, USB, input, SCSI, AHCI, VirtIO auxiliary bus,
AT24 and W25Q work. Source and self-test changes were split into functional
local commits. Nothing was pushed and Git history was not rewritten in this
round.

The final W25Q task added a Winbond SPI NOR driver and a synthetic W25Q256
test backend. Its focused QEMU run reports `22 passed, 0 failed` and reaches
normal poweroff.

## Functional commits

SPI:

- `b0e2b85 spi: add controller and device core`
- `e0f6221 spi: add synchronous message transfers`
- `a134276 spi: harden synchronous message validation`
- `495efbf spi: add in-memory subsystem selftest`

VirtIO I2C, SPI and GPIO:

- `67a2053 virtio: add I2C adapter driver`
- `3a64be0 virtio: add SPI controller driver`
- `b0772f0 virtio: add GPIO controller driver`
- `6fe2d06 virtio: add auxiliary driver selftests`
- `f52469c virtio: integrate auxiliary driver selftests`

Input, USB, SCSI and AHCI:

- `48ef6c7 input: add typed devices and event queues`
- `c246b84 input: add framework selftest`
- `cd5da26 usb: add protocol and configuration model`
- `b8c72b7 usb: add host core and synchronous transfers`
- `7f5b510 usb: add enumeration and virtual host selftest`
- `428e830 usb: integrate subsystem selftest`
- `0671e6c scsi: add synchronous disk subsystem`
- `d718ce3 scsi: integrate subsystem selftest`
- `4f88ee6 scsi: make host removal uninterruptible`
- `5ec8160 ahci: add PCI block device driver`
- `e9cd827 ahci: reject incomplete command states`
- `e1ccd2b ahci: integrate block driver selftest`
- `6bac517 ahci: honor SCSI transfer semantics`

MTD lifecycle, AT24 and W25Q:

- `10d8448 mtd: add safe device unregistration`
- `0793661 mtd: add partition teardown`
- `e957ea2 i2c: add AT24 EEPROM driver`
- `aac1af6 i2c: add AT24 EEPROM selftest`
- `26a4c61 mtd: add W25Q SPI NOR driver`
- `7426f5c mtd: add W25Q SPI NOR selftest`

## W25Q implementation

The driver supports JEDEC IDs from W25Q40 through W25Q512 and publishes each
chip through MTD. It provides:

- 3-byte `READ`, `PAGE PROGRAM` and 4 KiB `SECTOR ERASE` commands up to 16 MiB
- dedicated 4-byte `0x13`, `0x12` and `0x21` commands above 16 MiB
- WREN/WEL validation and BUSY polling with program and erase timeouts
- read-side BUSY synchronization
- writes split at every 256-byte page boundary
- MTD registration, fixed-partition parsing and teardown
- rollback quarantine when an MTD teardown cannot safely complete
- SPI ID and OF matching, including W25Q40 and generic `jedec,spi-nor`

The self-test uses an 8 KiB sparse backend at address `0x01000000` while
advertising the W25Q256's real 32 MiB capacity. It covers:

- JEDEC `ef4019` probe and published MTD geometry
- four-byte read, program and erase opcode/address encoding
- page-boundary splitting with realistic page-wrap behavior
- WREN, WEL and multi-poll BUSY state transitions
- waiting for BUSY before reads
- NOR one-to-zero programming semantics
- aligned sector erase and adjacent-sector preservation
- zero-length and out-of-range MTD requests
- root MTD and child-partition cleanup during SPI unbind
- unknown JEDEC rejection without MTD residue

The integration check is fixed at:

```
=== W25Q self test done: 22 passed, 0 failed ===
```

## Subagent review

`/root/at24_driver` reviewed existing self-test patterns and W25Q lifecycle
coverage. `/root/w25q_driver` audited the driver and the completed synthetic
backend. Review findings incorporated in the implementation include W25Q40
matching, read-side BUSY synchronization, defensive erase validation, MTD
partition teardown coverage and a fixed integration assertion count.

The current self-test deliberately focuses on the W25Q256 four-byte path. A
dedicated runtime case for the shared three-byte command path, forced timeout,
and injected partial-transfer failures remains additional coverage rather than
a blocker for the requested implementation.

## Verification

Both W25Q translation units passed normal compilation and GCC static analysis:

```
make -B kernel/drivers/mtd/w25q.c.o
make -B kernel/drivers/mtd/w25q.c.o CFLAGS=-fanalyzer
make -B kernel/drivers/mtd/w25q-selftest.c.o
make -B kernel/drivers/mtd/w25q-selftest.c.o CFLAGS=-fanalyzer
```

Multiple complete `make -j4` builds succeeded. The final focused QEMU command
was:

```
timeout 180s qemu-system-aarch64 \
  -machine virt,virtualization=off -cpu cortex-a710 \
  -smp 1 -m 128M -nographic -no-reboot \
  -kernel kernel.kern -initrd initramfs.cpio \
  -append 'loglevel=6 driver_selftest poweroff_after_test'
```

Result: W25Q 22/22, AT24 14/14, SPI 33/33, input 19/19, USB
26/26, SCSI 12/12, AHCI 9/9, VirtIO auxiliary 26/26, userspace
213/213, and normal poweroff.

The full command `utils/run-tests.sh -q -k` completed 88 checks with two
failures. Logs are retained at `/tmp/kernel-tests.RhoHNK`. `all-smp4` and
`verbose` both completed their guest tests and printed `Powering off`, then
hit a four-CPU shutdown exception at `0x4422000c` with `BAD MEM PERM` and
recursive `PANIC: Unhandled CPU Exception`. W25Q reported 22/22 in every log
that ran `driver_selftest`, including the affected four-CPU boot.

An isolated archive of pure `HEAD` was built under
`/tmp/test1-head.Gm4WCX/src` and rerun with the same four-CPU initrd command.
It powered off without the shutdown exception and W25Q again passed 22/22.
That archive does not contain the user's uncommitted `commands.lst`, errno,
memory, signal and hypervisor work, so it has separate older regulator and
toolbox assertion failures; the isolation result is evidence only for the
shutdown panic's ownership, not a claim that pure `HEAD` passes the full suite.

## Repository state

After each W25Q commit, the index was empty and all W25Q/build-integration
paths matched `HEAD`. The global worktree remains intentionally dirty only
because of pre-existing user changes and the untracked `agents/` reports.
Those files were neither staged nor reverted.

No history rewrite occurred, so no new backup reference was needed. Existing
rewrite backups remain:

- `backup/pre-split-877456b`
- `backup/pre-split-b3d3aa6`
- `backup/pre-usb-split-57151b8`

No push was performed.

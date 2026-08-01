# SPI subsystem implementation report

Date: 2026-08-01

## Outcome

Implemented a synchronous Linux-style SPI subsystem with controller, device,
driver, message and transfer abstractions. The subsystem builds into the kernel,
runs an in-memory controller self-test during `driver_selftest`, and passes the
complete QEMU test matrix.

No changes were pushed.

## Functional commits

The work was split by function rather than placed in one oversized commit:

1. `b0e2b85 spi: add controller and device core`
   - public SPI types, flags and registration APIs
   - controller/device/driver registries
   - ID and OF matching in either registration order
   - controller child enumeration from DT
   - mode, speed, chip-select and bits-per-word setup validation

2. `e0f6221 spi: add synchronous message transfers`
   - message construction and transfer chains
   - controller mutex serialization
   - synchronous transfer execution and chip-select handling
   - read, write, write-then-read and transfer-array helpers
   - transfer speed, word-size, 3-wire and bus-width validation

3. `a134276 spi: harden synchronous message validation`
   - bounded traversal for corrupt or cyclic transfer chains
   - message status reporting for validation errors
   - defensive controller operation and chip-select checks

4. `495efbf spi: add in-memory subsystem selftest`
   - synthetic two-chip-select memory controller
   - boot-time driver self-test integration
   - full harness assertion for the SPI result

## API and behavior

The public interface is in `include/kernel/spi.h` and includes:

- `spi_controller`, `spi_device`, `spi_driver`, `spi_device_id`
- `spi_board_info`, `spi_message`, `spi_transfer`
- controller, device and driver register/unregister paths
- driver-first and device-first binding
- OF compatible matching and device ID matching
- `spi_setup`, `spi_sync`, `spi_sync_transfer`
- `spi_write`, `spi_read`, `spi_write_then_read`
- SPI modes 0-3, active-high CS, 3-wire, loopback, no-CS, and
  dual/quad/octal TX/RX capability flags

Controller child enumeration parses enabled DT children with `reg`, required
`spi-max-frequency`, compatible or node-name identity, common SPI boolean mode
properties, TX/RX bus width, and optional bits per word. Malformed mandatory
properties cause controller registration to fail and roll back enumerated
devices.

Messages are serialized with the controller's sleepable mutex. The core always
deasserts chip select and calls `unprepare_message` after a transfer error.

## Self-test coverage

The in-memory test reports:

```
=== SPI self test done: 33 passed, 0 failed ===
SPI self test passed
```

It covers:

- controller registration and teardown
- driver-first and device-first binding
- setup, probe, remove and cleanup callbacks
- synchronous write, read, write-then-read and full-duplex transfers
- message prepare/unprepare and actual-length/status reporting
- active-low and active-high chip-select polarity
- `cs_change` deassert/assert behavior
- per-transfer speed override
- invalid chip select and duplicate chip select rejection
- unsupported mode and bus-width rejection
- partial 16-bit word rejection
- 3-wire full-duplex rejection
- corrupt/cyclic message chain rejection
- injected controller failure releasing CS and the controller mutex

## Verification

Build:

```
make -j4
```

Result: success.

Focused QEMU boot:

```
timeout 180s qemu-system-aarch64 -machine virt,virtualization=off \
  -cpu cortex-a710 -smp 1 -m 128M -nographic -no-reboot \
  -kernel kernel.kern -initrd initramfs.cpio \
  -append 'loglevel=7 driver_selftest poweroff_after_test'
```

Result: SPI 33/33, userspace 213/213, normal poweroff. Log:
`/tmp/spi-selftest.log`.

Full regression:

```
utils/run-tests.sh -q -k
```

Result: `PASS: 81 checks, 0 failures`. Logs:
`/tmp/kernel-tests.N0iIrh`.

The SPI self-test passed in SMP 1/2/4, bare-root, debug and UEFI logs.

## Repository state and limits

The pre-existing backup branch remains unchanged:
`backup/pre-split-877456b` at `877456b`.

This round did not rewrite Git history, so no additional rewrite backup was
needed. The existing unrelated user changes and generated `commands.lst` and
`kernel.sym.cmd` remain uncommitted. The `agents/` directory also remains
outside the source commits.

QEMU `virt` has no SPI controller node, so the real-hardware controller path and
DT child enumeration could not be exercised against an actual SPI controller.
This round deliberately does not include an asynchronous API or a hardware SPI
controller driver.

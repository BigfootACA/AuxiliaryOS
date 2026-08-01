# Driver subsystems

Everything in this file was added after `0a4cc51` and is committed in focused
local changes. The implementation arrived in several waves: shared Linux-style
subsystems, VirtIO and QEMU platform drivers, then SPI, USB, expanded input,
SCSI/AHCI, VirtIO auxiliary drivers, AT24 and W25Q.

Read [`07-current-state.md`](07-current-state.md) for what currently boots. Not
all of this is runtime-verified.

## Shared infrastructure these depend on

Added first, because every subsystem needs it.

### Sleepable locks

`include/kernel/sync.h`, `kernel/task/sync.c`.

`mutex` and `completion` on top of the existing wait queues. Needed because a
spinlock cannot be held across an I2C transfer or a block I/O wait.

- `mutex_init/lock/trylock/unlock/is_locked`
- `completion_init/reinit`, `complete`, `complete_all`, `wait_for_completion`

Both use `wait_queue_wait_guarded()`, so registration on the queue happens under
the object's own lock and a wake cannot slip in before the sleep.

There is no timeout variant. An earlier draft had one; it was removed because
the timed path could not be made race free against `complete()` without a
deeper change to the wait queues.

### OF phandle specifiers

`include/kernel/of.h`, `kernel/drivers/base/of.c`.

Provider/consumer bindings all need the same parse, so it exists once:

- `of_phandle_args` with `OF_MAX_PHANDLE_ARGS` (8)
- `of_find_node_by_phandle`
- `of_count_phandle_with_args`
- `of_parse_phandle_with_args`, `_with_fixed_args`, `_by_name`

**Return convention trap.** These return *positive* errno. The older scalar
readers in the same file (`of_read_u32` and friends) return *negative* libfdt
errors. Do not write one `< 0` test that covers both.

### Direct DMA

`include/kernel/dma.h`, `kernel/drivers/base/dma.c`.

Minimal, honest about its limits: direct physical mapping, no IOMMU, no
`dma-ranges`, no DMA mask.

- `dma_is_coherent` walks the device and its ancestors for `dma-coherent`
- `dma_alloc_coherent` / `dma_free_coherent` — page-aligned, zeroed
- `dma_map_single` / `dma_unmap_single` — `mm_virt_to_phys`, `UINT64_MAX` on failure
- `dma_sync_single_for_cpu` / `_for_device`

Coherent devices get a barrier; non-coherent get real cache maintenance.

Known unsound, documented in [`08-open-issues.md`](08-open-issues.md):
`dma_alloc_coherent` returns ordinary cached memory and synchronizes once, which
is not coherent-allocation semantics on a non-coherent system. It is correct on
QEMU `virt`, where everything is marked `dma-coherent`.

### Interrupt trigger configuration

`include/kernel/irq.h`, `kernel/kernel/irq.c`, `kernel/drivers/intc/gic-v2.c`,
plus `of_irq_get()` in `kernel/drivers/base/of.c`.

- `irq_type` enum with DT-compatible values
- `irq_chip.set_type` and `irq_set_type()`
- GICv2 implements it through `GICD_ICFGR`
- `of_irq_get(node, index, &irq, &type)` inherits `interrupt-parent`, reads
  `#interrupt-cells`, and translates the GIC 3-cell form

The GIC only accepts `IRQ_TYPE_EDGE_RISING` and `IRQ_TYPE_LEVEL_HIGH`; polarity
is not in ICFGR on GICv2. Everything else returns `ENOTSUP` rather than being
silently misprogrammed.

`of_irq_get` understands only the GIC 3-cell format. No `interrupts-extended`,
no other controllers.

## Wave 1: seven subsystems

### block

`include/kernel/block.h`, `kernel/drivers/block/`.

`bio` / `bio_vec` / `request` / `request_queue` / `gendisk` /
`block_device_operations`, `submit_bio`, `blk_read/write/flush`, `add_disk`.

- FIFO request queue, spinlock protected, completion waited outside the lock
- `submit()` may complete asynchronously; the core waits on `bio->done`
- `/dev/*` block nodes through `devfs_register(..., FILE_BLOCK, ...)`
- unaligned file I/O uses a logical-block bounce buffer, never a silent truncate
- MBR primary partitions only
- RAM disk backend; `block_selftest` covers 6 checks

`bio_op` is `READ`/`WRITE`/`FLUSH`. No discard, no write-zeroes, no multiqueue,
no disk unregister.

### MTD

`include/kernel/mtd.h`, `kernel/drivers/mtd/`.

`mtd_info` plus read/write/erase ops, registration with index and name lookup,
`/dev/mtdN` character nodes on major 90.

- `fixed-partitions` parsed from DT, with overlap/bounds/read-only checks
- partitions translate offsets onto the parent
- RAM NOR backend: erase to `0xff`, writes may only clear bits
- `cfi.c` drives real `cfi-flash`; see below
- registration reserves the index before publishing, so a failed devfs
  registration cannot leave a half-visible device

### PCI / PCIe

`include/kernel/pci.h`, `kernel/drivers/pci/`.

This started as **the user's own uncommitted WIP** and was completed in place,
not rewritten. Existing structure was preserved.

Repaired: a syntax error in `gic-v2m.c`, a missing `<string.h>`, a missing
`kernel/fdt.h`, and the two files the Makefile already referenced but which did
not exist (`ecam.c`, `selftest.c`).

Added or finished:

- generic ECAM host driver: `reg`, `bus-range`, `linux,pci-domain`, PCI `ranges`
- config space access with alignment and size validation
- recursive bus enumeration including type-1 bridges
- BAR sizing and assignment, 32-bit BARs kept below 4 GiB
- bridge forwarding windows
- INTx routing through the DT `interrupt-map` swizzle
- GICv2m single-vector MSI
- `pci_find_next_capability()` with TTL, bounds, and loop detection, needed for
  VirtIO's several vendor capabilities
- `pci_selftest()` against a mock configuration space

**ECAM probe bug worth remembering.** It first failed `EINVAL` because the host
sits under `simple-bus` and device scanning runs before the parent bus has
translated child resources, so `dev->res` was empty. `ecam.c` now parses `reg`
using the parent's cells and calls `device_mem_add_locked()` itself.

On QEMU this reaches `PCI ECAM domain 0, buses 0-255`, and with
`-device virtio-net-pci` it enumerates the endpoints.

Not implemented: hotplug, AER, SR-IOV, IOMMU, MSI-X, multi-vector MSI.

### GPIO and pinctrl

`include/kernel/gpio.h`, `include/kernel/pinctrl.h`, `kernel/drivers/gpio/`,
`kernel/drivers/pinctrl/`.

GPIO: chip registry, descriptor consumers, `#gpio-cells`, lookup by property
name and index, request/free, direction, value, active-low, single-ended flags,
and GPIO hogs.

pinctrl: provider registry, pins/groups/functions, mux, bias/drive/input
config, `pinctrl-N` / `pinctrl-names` states and default application.

A combined virtual provider in `pinctrl/virtual.c` backs the tests;
`gpio_pinctrl_selftest` covers 13 checks.

No GPIO IRQ domain. See the PL061 note below for why that matters.

### I2C

`include/kernel/i2c.h`, `kernel/drivers/i2c/`.

Adapter, algorithm, message, client, driver, ID and OF matching. Binding works
in either order — client first or driver first.

- `i2c_transfer` with multiple messages and repeated start
- 7-bit addressing; 10-bit is expressed in the API but returns `ENOTSUP`
- transfers serialized with the new sleepable mutex
- DT child enumeration off the adapter node
- SMBus byte, byte-data, word-data helpers
- dummy adapter with an in-memory EEPROM and register device for the selftest

`i2c_smbus_read_*` returns the data value or a positive errno, which is
ambiguous for large word values. Recorded in [`08-open-issues.md`](08-open-issues.md).

### clk

`include/kernel/driver/clock.h`, `kernel/drivers/clock/`.

Grew the existing provider-only dispatch into a provider/consumer framework
while keeping `clock_call_*` working.

- `clk` consumer handles, `clk_get` / `clk_get_optional` / `clk_put`
- `clocks` + `clock-names` + `#clock-cells` resolution, `EPROBE_DEFER` when the
  provider has not registered yet
- prepare and enable reference counts
- get/round/set rate, get/set parent, rate propagation
- generic fixed-rate, fixed-factor, gate, divider, and mux clocks
- provider callbacks are never invoked while the registry lock is held

The sunxi driver now returns `ENOTSUP` for what it does not implement instead
of reporting fake success.

### regulator

`include/kernel/regulator.h`, `kernel/drivers/regulator/`.

Descriptor, device, ops, and consumer handles. `<name>-supply` phandles,
min/max microvolt constraints, `always-on`, `boot-on`, enable reference counts,
parent supply chains enabled parent-first, cycle detection and recursion depth
limits, `EPROBE_DEFER` for unready providers.

Fixed and adjustable virtual providers; `regulator_selftest` covers 13 checks.

## Wave 2: VirtIO

`include/kernel/virtio.h`, `kernel/drivers/virtio/`.

Deliberately scoped to modern VirtIO 1.x, split virtqueue, one queue, one
outstanding request.

### Core — `core.c`

Transport-neutral. `virtio_device`, `virtio_driver`, ID tables, bidirectional
binding. Drives the status machine in spec order: reset, `ACKNOWLEDGE`,
`DRIVER`, read features, require `VIRTIO_F_VERSION_1`, write features,
`FEATURES_OK`, verify it stuck, then the function driver sets `DRIVER_OK`.

`virtio_transport_ops`: `get_status`, `set_status`, `get_features`,
`set_features`, `get_queue_size`, `setup_queue`, `del_queue`, `notify_queue`,
`reset`, `read_config`.

**Two private pointers, on purpose.** `vdev->priv` belongs to the transport and
`vdev->driver_data` belongs to the function driver. They were one field at
first; the block driver overwrote the PCI transport's state through it. Do not
merge them again.

### Split ring — `ring.c`

Standard little-endian descriptor, available, and used rings in coherent DMA
memory. Descriptor freelist, cookie map, 16-bit index wraparound by difference
rather than comparison.

- publishing takes the queue lock with `spinlock_lock_irqsave`
- explicit `dma_sync_*` around every ownership transfer
- interrupt handlers only acknowledge, drain used, and complete — no allocation,
  no logging, no sleeping
- a used ID that is out of range, not a chain head, or unmapped marks the queue
  broken instead of corrupting the freelist
- a failed mapping mid-chain rolls the whole chain back

### Transports

`mmio.c` — matches `virtio,mmio`, requires magic `0x74726976` and version 2.
`DeviceID == 0` returns success without registering, so the 31 unused QEMU slots
stay quiet. Feature select, queue registers, notify, ISR acknowledge, and
generation-stable config reads.

`pci.c` — matches `1af4:1040-107f`, walks all vendor capabilities, maps and
bounds-checks common/notify/ISR/device regions, validates the notify multiplier
against overflow, enables the device and bus mastering, prefers one MSI and
falls back to INTx, and enables the IRQ only after the function driver has
successfully probed.

### virtio-blk — `block.c`

Device ID 2, one queue, three-descriptor requests: header, data, status byte.
Negotiates `RO`, `BLK_SIZE`, and `FLUSH`. All `bio_vec`s gather into a single
128 KiB coherent bounce buffer, which sidesteps the absence of scatter-gather
DMA mapping; anything larger returns `E2BIG`. The interrupt only completes;
copy-back, status decoding, and `bio_endio` all happen in task context.

Publishes `vda` on major 254.

## Platform drivers described by QEMU's device tree

`fdtdump device.dtb` on QEMU `virt` shows what needed drivers. These were
written against the real DTB, not the stale `files/qemu.dts`.

### PL061 GPIO — `kernel/drivers/gpio/pl061.c`

`arm,pl061`, 8 lines, masked-data addressing, `apb_pclk` consumer, direction and
value, irqsave-serialized register updates. The parent IRQ 39 is read but left
disabled.

### input core and gpio-keys — `include/kernel/input.h`, `kernel/drivers/input/`

The input core now models keyboard, mouse, touchpad, touchscreen and button
devices. It tracks SYN/KEY/REL/ABS/MSC/SW/LED capabilities and carries a
128-event queue with producer/consumer synchronization. `gpio-keys` parses each
child's `gpios` and `linux,code` from the real DT, and a separate power-policy
handler consumes the power button. There is not yet a `/dev/input` ABI.

**Why it polls.** The DT power key is one line on a PL061 whose 8 lines share a
single parent GIC interrupt. The IRQ core has one handler per global ID and no
IRQ domain or chained dispatch, so `gpiod_to_irq()` would have to return the
same parent IRQ for every line — the second `irq_register` would fail and no
demux would happen. A polling task with debounce is honest about that; a fake
`gpiod_to_irq` would not be. The controller does **not** hardcode "line 3 means
power off"; the binding comes from DT.

### QEMU fw-cfg — `kernel/drivers/firmware/qemu-fwcfg.c`

`qemu,fw-cfg-mmio`. Validates the `QEMU` signature, reads the feature ID and the
file directory, serializes selector-then-stream access under a mutex. No DMA
interface. Reaches `fw-cfg id 0x00000003 with 9 files` on QEMU.

### CFI NOR — `kernel/drivers/mtd/cfi.c`

`cfi-flash`, both banks, `bank-width = 4`. CFI query, `QRY` validation,
geometry and command-set parsing, one `mtd_info` per bank. Current QEMU reports
32 MiB per bank; bank 0 begins at physical address zero and is reached through
the dedicated vmalloc alias. Both banks probe on ARM64 and ARM32. Write and
erase are enabled only for Intel `0x0001` and AMD `0x0002`; everything else is
read-only.

Erase and write were never exercised against the UEFI firmware banks, on
purpose.

### ARMv8 PMU — `include/kernel/pmu.h`, `kernel/drivers/pmu/armv8-pmu.c`

`arm,armv8-pmuv3`, cycle counter, overflow PPI when the IRQ core is ready, and a
small selftest. Only the probing CPU is initialized; `pmu_init_cpu()` still
needs calling from the secondary CPU path.

## Extended subsystem round

### SPI

`include/kernel/spi.h`, `kernel/drivers/spi/`.

Controller, device and driver registries; DT child enumeration; mode, speed,
chip-select and bits-per-word setup; synchronous messages and transfers under a
sleepable mutex. Helpers cover read, write, write-then-read and transfer arrays.
Validation rejects cyclic chains, invalid widths, partial words and unsupported
3-wire full duplex. The in-memory controller self-test covers 33 checks.

### VirtIO I2C, SPI and GPIO

`kernel/drivers/virtio/{i2c,spi,gpio}.c` bind function IDs through the existing
modern VirtIO core. Requests use the split-ring transport, validate device
responses and expose native I2C adapter, SPI controller and GPIO chip objects.
The combined synthetic suite covers 26 checks. It does not replace testing
against real implementations of the VirtIO auxiliary specifications.

### USB

`include/kernel/usb.h`, `kernel/drivers/usb/`.

Provides device/configuration/interface/endpoint models, host-controller
registration, control and synchronous transfer helpers, descriptor parsing,
address assignment and enumeration. A virtual host exercises enumeration,
configuration, transfer errors and teardown in 26 checks. No EHCI/XHCI or HID
class driver exists yet.

### SCSI and AHCI

`include/kernel/scsi.h`, `kernel/drivers/scsi/`, `kernel/drivers/ata/`.

The SCSI core provides hosts, devices, synchronous commands, INQUIRY/capacity
scanning and a disk bridge to the block layer. AHCI is a PCI driver with port
initialization, command-list/FIS setup and ATA command translation through the
SCSI layer. Their synthetic suites cover 12 and 9 checks. Real AHCI I/O and
error recovery still need device-backed coverage.

### AT24 EEPROM

`kernel/drivers/i2c/at24.c` binds common Atmel-compatible EEPROMs, handles
address widths, page-boundary writes and readiness polling, and cleans up on
unbind. The dummy I2C backend covers 14 checks.

### W25Q SPI NOR

`kernel/drivers/mtd/w25q.c` recognizes W25Q40 through W25Q512 and publishes an
MTD device. It implements JEDEC probing, WREN/WEL and BUSY handling, page-split
programming, sector erase, and dedicated four-byte commands above 16 MiB. MTD
and partition teardown support safe SPI unbind. The sparse W25Q256 backend
covers 22 checks, including four-byte command encoding and rollback.

## Build integration

Each subsystem has its own `Makefile` following the existing archive idiom. The
top-level `kernel/drivers/Makefile` gained one `include` per new directory, in
dependency order — providers before consumers:

```text
clock, regulator, pinctrl, gpio, i2c, spi, usb, virtio, input,
scsi, ata, pmu, block, mtd
```

`kernel/kernel/main.c` runs everything under one `driver_selftest` command-line
switch in provider-before-consumer order. `utils/run-tests.sh` adds that switch
plus assertions for clock, regulator, GPIO, input, USB, I2C, AT24, SPI, MTD,
W25Q, block, SCSI, AHCI, PCI, VirtIO core, VirtIO auxiliary and PMU results.

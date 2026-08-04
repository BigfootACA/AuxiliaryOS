# Open issues and deferred work

Focused ARM64 and ARM32 builds and boots currently pass. The latest complete
matrix has not been rerun; see [`07-current-state.md`](07-current-state.md) for
the exact verification boundary before treating an item below as reproduced.

## Shell language gaps

The shell is POSIX-oriented, not yet a complete POSIX shell. Its parser covers
simple commands, assignments, redirections, pipelines, lists, background jobs,
subshells/groups, `if`, `while`, `until`, and `for`. Important missing language
areas include:

- command substitution (`$(...)` and backticks);
- here-documents;
- `case`, shell functions, and arithmetic expansion;
- full POSIX field splitting, globbing, quoting edge cases, and special
  parameter semantics.

Interactive editing has history, completion, arrows, Home/End/Delete, and the
common Ctrl-A/E/B/F/D/K/U/W/L/P/N bindings. It is not a complete readline
implementation.

## Toolbox compatibility limits

The applets target common BusyBox/coreutils behavior, but are intentionally
smaller implementations:

- text processing and sorting use byte/ASCII semantics; there is no locale or
  Unicode collation layer;
- `sort` keeps input in memory rather than doing an external merge for very
  large files;
- `paste -d ''`, `tac -b/-s`, and multibyte `strings` encodings are not
  implemented;
- long options exist only where the corresponding short-option behavior is
  actually implemented;
- option permutation after operands is not uniformly GNU-like.

When adding an option, compare exact stdout, stderr, and exit status with both
GNU coreutils and BusyBox where they differ. Do not add a no-op long-option
alias for behavior the applet does not implement.

## Timekeeping limits

- PL031 is the only realtime-clock driver.
- `CLOCK_MONOTONIC` and `CLOCK_BOOTTIME` currently share the same underlying
  timer because suspend accounting does not exist.
- There is no timezone database; libc local time is UTC.
- `uptime` does not invent user counts or 1/5/15-minute load averages. The
  kernel does not yet maintain the accounting needed to report them honestly.
- There is no clock-setting syscall or RTC write path.

## Device and VFS limits

- `devtmpfs` uses a simple registered-device list and linear lookup. It is
  correct for the current small device count but is not a scalable device
  model.
- TTY nodes are created only for probed drivers. A QEMU `virt` PL011 machine
  has `ttyAMA0`; it must not fabricate `ttyS0` unless a 16550-class driver is
  present. `tty1` through `tty7` require a probed screen console.
- There is still no dentry cache, and path lookup walks the filesystem each
  time.

## Out-of-memory handling task list

The kernel currently returns `ENOMEM` immediately after buddy-allocation
failure.  A failed demand-page allocation is consequently reported to an EL0
task as `SIGSEGV`, and there is no coordinated reclaim or OOM-victim path.
Implement the following in focused commits, in order:

- [x] **Memory reclaim and low-watermark handling.** Add min/low/high free-page
  watermarks, allocation-context flags, bounded direct reclaim, and a shrinker
  registration API.  Reclaim callbacks must run without the buddy lock held,
  must not recurse indefinitely, and successful reclaim must retry allocation.
- [x] **OOM victim scoring and selection.** Score live user address spaces from
  their resident memory and sharing, select a deterministic highest-scoring
  victim, and exclude kernel/idle/exiting tasks and the allocating task when it
  is protected.
- [x] **`oom_score_adj` and unkillable-task protection.** Store the Linux range
  `[-1000, 1000]`, expose validated task accessors, incorporate the adjustment
  into scoring, and make `-1000`, PID 1, idle tasks, kernel tasks, and tasks
  without a releasable userspace address space ineligible.
- [ ] **Kill a victim and wait for address-space release.** Deliver `SIGKILL`,
  mark one shared address space as the active OOM victim, wait boundedly for
  teardown to return pages, and retry the failed allocation.  Physical OOM in
  demand paging must no longer be misreported as an ordinary segmentation
  fault.
- [ ] **Concurrent OOM suppression, retry, and logging.** Serialize OOM
  selection, let competing allocators wait for the active victim, cap reclaim
  and allocation retries, and emit one allocation-context/victim/accounting
  record per OOM event without logging while allocator locks are held.
- [ ] **Swap, page-cache reclaim, and memory compaction.** Reclaim clean
  file-backed cache first, provide a bounded anonymous-page swap path with
  correct page-table/TLB handling, and compact movable pages for higher-order
  requests.  Each backend needs accounting, failure rollback, and focused
  tests; allocations that cannot safely enter these paths must fail normally.

## Remaining UEFI cleanup

The earlier wrapper-project cleanup is complete and committed, but some likely
dead helpers remain and should be re-audited before deletion:

- `kernel/uefi/lib/char16.c` and inline helpers in
  `include/efi/efi_string.h`;
- `efi_status_to_errno`, `efi_errno_to_status`, and
  `efi_status_to_short_string` in `kernel/uefi/lib/string.c`;
- minor naming/include cleanup in `kernel/uefi/loader/`.

Verify every caller with `rg` before deleting these; they are deferred cleanup,
not known runtime defects.

## Larger architectural work

- Kernel code itself is non-preemptible; scheduling occurs on return to EL0.
- The remaining linked-list users were not all converted to queues or hash
  tables. Optimize only after demonstrating that a site is hot.
- No persistent storage filesystem is present. Real block paths now include
  `virtio-blk` and AHCI through SCSI, but nothing mounts from them.
- ARM32 PCI ECAM cannot represent QEMU's full 64-bit PCI resource window in
  the current ILP32 resource model and probes with `EOVERFLOW`.
- A wider ARM32 userspace run still has `getdents64` and extended-toolbox
  failures and later times out in the signal/sleep sequence. ARM32 SMP and
  UEFI have no current runtime coverage.
- The ARM64 O2 link historically needs an unavailable `__udivti3` helper in
  timer/RTC code.
- The last extended 88-check ARM64 matrix had two SMP-4 shutdown exceptions
  after all guest tests finished. The harness now gives UEFI 300 seconds and
  requires a clean QEMU exit, but neither SMP-4 shutdown nor UEFI has been
  rerun at the latest source tip.
- ARM64 `hyp.S` has no live EL2 tests and contains several suspicious legacy
  paths identified by review. Do not change it without register/ABI-level
  hypercall tests.

---

# Driver subsystem limits

See [`09-driver-subsystems.md`](09-driver-subsystems.md) for the committed
implementation scope behind these limits.

## Device model

The largest structural gap, and the source of the deadlocks in
[`06-bugs-found.md`](06-bugs-found.md).

- There is no generic `device_unregister`, refcounting, release callback or
  devres. FDT-created generic devices are permanent. I2C, SPI, USB, input,
  SCSI, VirtIO and MTD have scoped remove/unregister paths, but that is not a
  complete hotplug model.
- Locking around `probe` is fragile. A probe callback already owns its current
  `dev->lock` and must use `_locked` accessors for that device. Global provider
  registry lookup is allowed, but there is no lockdep to diagnose accidental
  self-recursion.
- `bus_driver` is only an address translator. It does no matching, so I2C, PCI,
  and VirtIO each maintain a separate registry and binding path.
- No `remove` path for generic drivers. `virtio-blk` cannot implement `remove`
  because the block layer has no disk unregister.

## DMA

- `dma_alloc_coherent` returns ordinary cached memory and synchronizes once at
  allocation. That is not coherent-allocation semantics on a non-coherent
  system, where the device updates the used ring continuously. It is correct on
  QEMU `virt`, which marks everything `dma-coherent`. Either map dedicated
  non-cacheable pages or reject non-coherent devices before trusting this
  anywhere else.
- `dma_map_single` translates only the first address and cannot prove the range
  is physically contiguous. `virtio-blk` works around this with a bounce
  buffer; nothing else should map arbitrary multi-page buffers.
- No `dma-ranges`, no DMA mask, no IOMMU, no scatter-gather.
- Streaming DMA buffers are not cache-line isolated. On a non-coherent system
  the invalidate would discard dirty bytes sharing the first or last line.

## Interrupts

- `of_irq_get` understands only the GIC 3-cell `interrupts` form. No
  `interrupts-extended`, no other controllers.
- `irq_set_type` accepts only rising edge and active-high level; GICv2 cannot
  express polarity in ICFGR.
- One handler per interrupt ID. No sharing, so two devices on one INTx line
  cannot both register.
- No IRQ domain, no chained/cascaded controllers, no virtual IRQ allocation.
  This is what blocks GPIO line interrupts — see below.
- GICv2m MSI vectors are left at the distributor default trigger rather than
  being explicitly configured edge.
- No softirq, tasklet, or workqueue. Interrupt handlers must do everything
  inline or defer to a task through a completion.

## VirtIO

Scoped deliberately. Not implemented:

- packed virtqueues, indirect descriptors, event index
- multiple queues per device, multiple outstanding requests per queue
- MSI-X and multi-vector MSI
- `VIRTIO_F_ACCESS_PLATFORM` / IOMMU
- legacy-only devices — QEMU MMIO needs
  `-global virtio-mmio.force-legacy=false`
- device configuration-change notifications; the ISR bit is acknowledged and
  dropped
- function drivers currently cover block, I2C, SPI and GPIO; net, console,
  input and rng are still absent.

`virtio-blk` copies every request through a single 128 KiB bounce buffer and
serializes on one outstanding request, so throughput is not representative.

## GPIO line interrupts and gpio-keys

`gpio-keys` polls with debounce instead of using interrupts. This is a
deliberate choice, not an oversight.

PL061 has eight lines behind one parent GIC interrupt. With one handler per IRQ
ID and no IRQ domain, `gpiod_to_irq()` could only return the same parent IRQ for
every line; the second `irq_register` would fail and nothing would demux the
MIS/ICR registers. Doing it properly needs a GPIO IRQ domain with virtual IRQ
allocation and chained dispatch in the IRQ core, plus a `gpio_ops.to_irq`.

Adding `gpiod_to_irq` alone would look right and not work.

## Per-subsystem gaps

- **block** — no discard or write-zeroes, no multiqueue, no request timeout or
  cancellation, no disk unregister, MBR only.
- **MTD** — CFI write and erase are only enabled for Intel `0x0001` and AMD
  `0x0002`, and were never exercised against the UEFI firmware banks on purpose.
  No NAND, ECC, bad-block handling, UBI, or mtdblock.
- **PCI** — no hotplug, AER, SR-IOV, IOMMU, or MSI-X. `pci_irq_vector()`
  returns a *positive* errno on failure while returning a non-negative IRQ on
  success; a `< 0` test misreads a failure as IRQ 22. Fix the convention before
  relying on it.
- **I2C** — no slave mode, no full SMBus set, 10-bit addressing returns
  `ENOTSUP`. `i2c_smbus_read_*` returns the data value or a positive errno in
  the same `int`, which is ambiguous for large word values; it needs an
  out-parameter.
- **clk** — no notifiers, no `assigned-clocks`, no rate-change propagation to
  children.
- **regulator** — no suspend states, no coupling, no current limits.
- **PMU** — only the probing CPU is initialized. `pmu_init_cpu()` needs calling
  from the secondary CPU path, the way the timer does it.
- **fw-cfg** — no DMA interface, and files are not exposed through the VFS.
- **input** — typed keyboard, mouse, touchpad, touchscreen and button devices
  and 128-event queues exist, with SYN/KEY/REL/ABS/MSC/SW/LED capability bits.
  There is still no `/dev/input` character-device ABI, grab, force feedback or
  multitouch slot protocol.

## Endianness

The whole tree assumes little-endian. VirtIO ring accessors have byte-swap
macros that compile to nothing here, but the MMIO transport register accessors
and the device-config readers do not convert at all. On a big-endian target they
would be wrong.

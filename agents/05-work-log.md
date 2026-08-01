# Work log

Major completed work, oldest first. The opening list records the original
baseline through `0a4cc51`; later committed rounds are summarized below and in
the dated reports. Current verification boundaries are in
[`07-current-state.md`](07-current-state.md).

```
99a32d3 mm: add a kernel memtester, and widen every test suite
98284ef irq: add a GICv2 driver and a timer tick, and preempt user mode
abec171 fs: add a per process file descriptor table
451f0e1 task: add a Linux compatible signal system
661050f fs: add pipes, and map files into memory
3aa385f mm: rewrite the physical map normalizer as a sweep line
54d1245 lib: add a FIFO queue and a hash table, and use them where a list was wrong
426bcc2 arm64: stop leaking kernel stack on every exception from EL0
d57b2e7 log: replace the linked list buffer with a ring
8794650 arm64: mask interrupts while returning to EL0
9667eb0 tmpfs: hash directory names and give readdir a cursor
bb5f5d4 uefi: fix booting as an EFI application
cd72896 uefi: delete the wrapper project's leftovers
9f64bc0 kernel: add Linux-compatible device files
6436e81 user: add a POSIX shell and toolbox
9159647 qemu: generate the device tree and support KVM
0ce916d log: hide routine task lifecycle messages
d05d66f system: finish tty, init and shell integration
dee37e7 user: align toolbox applets and add getty
7515922 user: expand toolbox with BusyBox-compatible applets
0a4cc51 user: improve toolbox compatibility and time support
```

## 1. Memtester and wider tests (`99a32d3`)

Merged the outstanding feature branches to master, then added a kernel
memtester running the classic patterns over real buddy and vmalloc memory
(`memtest=<size>`), and widened every existing suite.

## 2. Interrupts and preemption (`98284ef`)

The user was asked whether to accept the no-interrupt limitation or build the
foundation first, and chose to build it: a GICv2 driver plus the ARM generic
virtual timer (CNTV, INTID 27 = PPI 11). Preemption happens on return to EL0
only; the kernel stays non-preemptible.

This is what made the scheduler genuinely time-sliced rather than cooperative —
which was the answer to "现在调度器支持时间片轮换吗？".

## 3. File descriptors (`abec171`)

A per-process fd table. Scope chosen by the user: the basics plus `pipe2` and
file-backed `mmap`. `struct file` is the open file description, and because
there is no dentry cache, `dup` and `fork` semantics fall out for free.

## 4. Signals (`451f0e1`)

Linux-compatible, per the user's choice of a real `rt_sigframe` over a
simplified frame: `uc_mcontext` at `0xB0`, `struct sigaction` at 32 bytes with
`sa_restorer`, and a sigpage trampoline (`mov x8,#139; svc #0`).

## 5. Pipes and file mmap (`661050f`)

Completed the fd scope agreed above.

## 6. Physical map sweep line (`3aa385f`)

The user's own assessment was that the doubly-linked-list merge was "very poor"
and asked whether a better algorithm existed. It did: a sweep line over a static
`memory_map phy_map[MEM_MAP_MAX]`, the same approach as Linux's
`sanitize_e820_table`, with `mem_type_priority()` resolving overlaps and a
binary search for lookup. **O(N³) → O(N²) in one pass.**

## 7. Container audit (`54d1245`)

The user then asked for a repo-wide audit of the heavy doubly-linked-list use.
Added two containers and used them where a list was the wrong shape:

- `list_queue` — FIFO with a tail pointer, O(1) push/pop/remove/empty.
- `hashmap` — intrusive chained, FNV-1a.

Applied to the scheduler run queues (now per-priority queues plus a
`__builtin_ctzll` bitmap) and the wait queues. **Both O(N) → O(1).** Also
documented that `list_obj_add` is O(N) while `list_obj_insert` is O(1), which
was not previously obvious to callers.

## 8. Kernel stack leak (`426bcc2`)

First item of the "按你的建议顺序来" ordering: hunt the fork bug. See
`06-bugs-found.md` — the EL0 exit path was not restoring SP_EL1, losing 48 bytes
per exception.

## 9. Log ring (`d57b2e7`)

Second item. The linked-list log buffer cost 3.9 ms per line and was still
growing (5.9 ms by the end of a boot). Replaced with a 64 KiB static byte ring
with monotonic offsets and padding records at wrap. **Flat 0.46 ms.**

## 10. Return-to-EL0 interrupt mask (`8794650`)

An interrupt taken during the return to EL0 clobbers `ELR_EL1`/`SPSR_EL1`.
Diagnosed from a register dump showing a kernel PC alongside a user LR and FP.
`msr daifset, #0xf` at the top of both `arch_enter_user` and
`arch_user_return`. **2 crashes in 24 boots → 0 in 48.**

## 11. tmpfs (`9667eb0`)

Third item of the ordering, deferred once at the user's instruction ("先把BUG修好").
Directory children gained a `hashmap by_name` beside the list, and `readdir`
gained a cursor so it resumes rather than rescanning.

## 12. UEFI boot (`bb5f5d4`)

UEFI boot had never actually worked. Four separate problems, all fixed:

- A 2 MiB `memalign` out of the 111 KiB early pool. Now the FDT is built
  directly into firmware pages.
- EDK2 on `virt` publishes ACPI and **no device tree at all**. Added the
  three-step `find_fdt` search and a `create_fdt` fallback.
- No initrd. Added `uefi_loader_read_file` and `uefi_loader_load_initrd`, which
  writes `linux,initrd-start`/`linux,initrd-end` into the tree.
- No command line. Added the `\cmdline.txt` fallback.

Plus the PE `SectionAlignment` correction from `0x10000` to `0x1000`.

## 13. UEFI dead-code cleanup (`cd72896`)

Triggered by "把这个死代码删掉，然后检查并整理uefi和stub框架". An audit found a
large amount of leftover scaffolding from an abandoned "wrapper" project — a
userspace EFI emulation with SDL2/VNC backends — still declared in headers.

Deleted `kernel/uefi/wrapper/` entirely, `include/efi/efi_file.h`,
`device_path.h`, `efi_template.h`, `efi_context.h`, `mm_add_heap`,
`uefi_loader_alloc_heap`, `efi_table_calc_sum`, `efi_timestamp_to_time`, and
the dangling SDL2/VNC/POSIX-fd GUIDs and constructors from four protocol
headers.

Added: `uefi_loader_dump_cfg_tables`. Made `uefi_free_memory_map` static.

The intermediate build failure recorded by the old handoff was fixed in this
commit; it is historical, not current work.

## 14. Linux-compatible devices (`9f64bc0`)

Added VFS symbolic links, character/block special nodes, the device registry,
and tmpfs-backed devtmpfs. Registered `mem`, `null`, `zero`, `full`, `kmsg`,
and `console`, plus a TTY layer with Linux major/minor behavior. Added the file
syscalls and tests needed to exercise `mknodat`, `readlinkat`, no-follow rules,
and special-device binding.

## 15. Shell and initial toolbox (`6436e81`)

Added a userspace shell with script grammar, process groups, job control, line
editing, and the initial multi-call toolbox. This commit also expanded the
userspace syscall/libc surface required by a real shell rather than a
kernel-launched command loop.

## 16. Generated DTB and KVM (`9159647`)

Added `device.dtb` generation from QEMU's actual `virt` model. QEMU make targets
now select KVM with `-cpu host` on a capable AArch64 host and otherwise use TCG
with `cortex-a710`.

## 17. Quiet normal logs (`0ce916d`)

Moved routine task queue/start/exit, fork/exec, ELF segment, archive, IRQ dump,
and syscall-exit messages to VERBOSE. Added harness checks proving INFO hides
them and `loglevel=8` still exposes them.

## 18. TTY, init, and shell split (`d05d66f`)

Removed TTY name policy from the TTY core. Serial drivers now declare prefixes,
major/minor ranges, starting indices, and counts; the core automatically
registers the nodes and `/dev/console`.

Made `kernel_main` the required PID 1 owner of userspace init. Moved regression
code from `kinit` into `ktest`; init now supervises getty/test children. Split
the shell into responsibility-based files, each below 300 lines.

## 19. Coreutils alignment and getty (`dee37e7`)

Reworked the initial toolbox into focused applet modules with substantially
closer BusyBox/coreutils output and exit behavior. Added a real getty path and
included the shell/toolbox/getty artifacts in both initramfs and built-in kifs.

## 20. Toolbox expansion (`7515922`)

Added comparison, encoding, filesystem-node, line, process-name, session, and
text applets. Tightened numeric parsing and extended ktest coverage for the
new commands and edge cases.

## 21. Time and compatibility pass (`0a4cc51`)

Added the RTC framework, PL031 driver, `clock_gettime`, standard `timespec`, and
userspace calendar conversion. Implemented `date` and `uptime` using real
realtime/boottime values.

Added common long options, fixed value consumption for option-looking
arguments, and changed `ls` to default to width-aware multi-column output while
reserving one-entry-per-line output for `-1`/long format. Added `sort`, `paste`,
`fold`, `strings`, `tac`, `pstree`, and `timeout`, plus direct BusyBox-style
regressions. Final verification: 70 harness checks, zero failures; ktest 213.

---

# Later committed rounds

## 22. Seven Linux-style driver subsystems

Requested as one subsystem per parallel agent, with a coordinator integrating:
block, MTD, PCI/PCIe, GPIO with pinctrl, I2C, clk, and regulator.

Shared groundwork had to land first, because the subsystems all needed the same
two things and would otherwise each have invented their own:

- OF phandle specifier parsing (`of_phandle_args` and the `of_parse_*` family)
- sleepable `mutex` and `completion` on top of the existing wait queues

Scope was fixed up front: a real provider/consumer model, OF integration,
concurrency and error semantics, at least one runnable backend, and a self-test
per subsystem. Explicitly excluded: modules, hotplug, sysfs, devres, full PM.
Unsupported operations return `ENOTSUP` rather than pretending to succeed.

PCI was different from the rest — the user already had substantial uncommitted
PCI work in the tree. That was completed in place: build breakage repaired, the
two files the Makefile referenced but that did not exist were written, and the
generic ECAM host driver was added so the thing actually enumerates. It was not
rewritten.

Result at the time: 74 of 77 harness checks, with all three failures outside the
new code. Every subsystem self-test passed.

## 23. VirtIO and the rest of the device tree

Requested after reading `fdtdump device.dtb`, in that order: VirtIO framework
first, then drivers for whatever the device tree actually describes.

The real DTB was the specification. It showed 32 `virtio,mmio` slots, a PL061
GPIO controller with a `gpio-keys` power key on line 3, `qemu,fw-cfg-mmio`, two
64 MiB `cfi-flash` banks, and PMUv3 — none of which had drivers. It also showed
that `files/qemu.dts` is stale and does not match, so it should not be trusted
for this.

More groundwork first, for the same reason as before:

- a minimal direct-mapping DMA layer
- `of_irq_get`, `irq_type`, `irq_set_type`, and GICv2 `ICFGR` support

Then VirtIO, scoped to modern 1.x with split virtqueues and a single queue:
transport-neutral core, split ring, MMIO transport, modern PCI transport, and
`virtio-blk` onto the existing block layer. Then PL061, a minimal input core
with `gpio-keys`, fw-cfg, CFI NOR, and the ARMv8 PMU.

`virtio-blk` reached real I/O — `vda: 16384 sectors, logical block 512`, exactly
the attached 8 MiB scratch image.

Two decisions worth keeping:

- `gpio-keys` polls rather than using interrupts. PL061's eight lines share one
  parent IRQ and the IRQ core has no domain or chained dispatch, so
  `gpiod_to_irq()` cannot be given correct semantics yet. A polling task with
  debounce is honest; a `gpiod_to_irq` that returns the parent IRQ for every
  line would look right and silently not work.
- CFI write and erase are enabled only for command sets that were actually
  identified, and were never exercised against the UEFI firmware banks.

## 24. Probe lock recursion (`3eda783`)

Integrating the two waves exposed a structural problem rather than a driver bug.
`device_probe_all()` held the global `devs_lock` across every probe, and
`probe_one()` held that device's own lock as well — so a probe ran with both
locks held. Provider/consumer lookups re-enter the registry through
`device_find_by_node()`, and the spinlocks are not recursive.

That is why VirtIO hung on its first ring allocation and PL061 hung immediately
after fw-cfg. Neither produced any output; a spinlock deadlock is silent.

Both halves are fixed and verified. `dma_is_coherent()` uses
`device_get_fdt_locked()` because probe already owns `dev->lock`, and
`device_probe_all()` no longer holds the global registry lock across callbacks.
The generic device registry only grows during the pre-probe scan, so provider
lookups can safely take `devs_lock` during probe.

The original oversized driver commit was backed up and split into focused
commits from `8538f54` through `83dfba6`. The replacement tree was byte-for-byte
equivalent and passed an 80-check matrix. See report 10 for the backup refs and
equivalence hashes.

## 25. SPI subsystem

Added a synchronous Linux-style SPI controller/device/driver core, message and
transfer validation, DT child enumeration and an in-memory controller backend.
The work was split into `b0e2b85`, `e0f6221`, `a134276` and `495efbf`; the SPI
self-test covers 33 checks. A complete matrix at that point passed 81 checks.

## 26. Extended driver subsystems

Added VirtIO I2C/SPI/GPIO, typed input devices and queues, USB enumeration and
synchronous transfers, SCSI disks, PCI AHCI, AT24 EEPROM and W25Q SPI NOR. MTD
unregistration and partition teardown were added so W25Q probe/remove rollback
does not leave published devices. Source and tests were kept in the focused
series listed in report 12.

The last complete extended-driver matrix ran 88 checks. It found two SMP-4
shutdown exceptions after all guest tests completed; the other 86 checks
passed. Synthetic focused results included SPI 33/33, input 19/19, USB 26/26,
SCSI 12/12, AHCI 9/9, AT24 14/14, W25Q 22/22 and VirtIO auxiliary 26/26.

## 27. ARM32 support

Added an ARMv7-LPAE MMU, relocation, exception vectors, context switching,
user entry, syscall dispatch, signal frames, native ELF32 loading, EABI-safe
shared layouts and an ARM32 userspace runtime. QEMU integration generates the
matching ARM32 DTB and boots a high-linked image. The final compatibility fixes
were split from `faba795` through `cf4e957`; report 13 records the wider series.

ARM32 O0 and O2 builds passed at that round and O0 reached the login prompt.
The current source was later rebuilt O0 and rerun through the memory suite, but
the latest full ARM32 userspace and O2 runtime results remain incomplete.

## 28. errno, exec signals and physical-zero mapping

The remaining pre-ARM32 worktree was organized into four focused commits:

- `3506332` avoids the new errno macro in the ARM64 hypervisor response field;
- `2d07281` routes libc errno through stable accessor storage;
- `bc0420d` preserves blocked pending signals and siginfo across successful
  exec while resetting caught dispositions;
- `cdef46f` gives devices beginning at physical zero a vmalloc alias so the
  virtual null guard remains intact.

Subagent review then found that an ARM64 mapping failure freed only the root of
an unattached page-table subtree. `945262d` makes that cleanup recursive.
`f112011` narrows the alias API to physical-zero ranges, preventing it from
becoming a generic conflicting-memory-attribute interface. Fresh ARM64 and
ARM32 memory suites both passed 257 checks; ARM64 userspace passed 218 checks.

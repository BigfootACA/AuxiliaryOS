# Architecture

## Boot paths

Each architecture puts a Linux boot header and an EFI application header in
the same `kernel.kern`. ARM64 uses a Linux `Image` plus PE32+; ARM32 uses the
Linux ARM boot header plus PE32. The architecture-specific
`kernel/arch/*/link/linux/header.S` lays out the Linux header first, followed by
the PE header and section table. On ARM64, `ccmp x18,#0,#0xd,pl` also supplies
the `MZ` magic; ARM32 uses the equivalent dual-purpose header sequence.

| Entry | Reached from | Path |
|---|---|---|
| `linux_post_entry` | QEMU `-kernel`, or any Linux-style bootloader | validates the architecture's DTB argument, records the loaded image, relocates when required, then enters the kernel |
| `efi_post_entry` | UEFI firmware | validates the handle and system table, records the loaded image, then enters `efi_main` through the architecture wrapper |

ARM64 also validates the current EL and accepts EL1 or EL2. ARM32 validates its
boot registers, relocates the high-linked image, installs the ARMv7-LPAE MMU,
and enters SVC-mode kernel code. ARM32 direct boot is runtime-tested; its EFI
entry currently has build coverage only.

### PE section alignment

`SectionAlignment` **must** be `0x1000`, matching what `kernel.lds.S` actually
does (it aligns every section to 0x1000). It used to claim `0x10000`, which also
made `SizeOfImage` invalid, since the PE spec requires it to be a multiple of
the section alignment. EDK2 loads the image in one piece and did not care, but a
loader that placed sections individually would have scattered them.

## The UEFI loader

Lives in `kernel/uefi/`:

- `lib/` — spec-level helpers: GUID formatting, config table lookup, string
  conversion, `efi_check_st`/`_bs`/`_rt` sanity checks.
- `loader/` — the actual boot logic: `entry.c`, `image.c`, `fdt.c`, `mem.c`.
- `runtime/` — what survives `exit_boot_services`.

`efi_main` (in `loader/entry.c`) runs in this order:

1. Validate system table, boot services, runtime services.
2. `mm_heap_init()` — the early pool over `.setup.heap`, about 111 KiB.
3. Register the firmware console as a log sink named `uefi-stdout`.
4. Log firmware vendor and revision, dump the configuration tables.
5. `uefi_loader_parse_image` — find the boot volume, get the command line.
6. `uefi_loader_proc_fdt` — obtain a device tree.
7. `uefi_loader_load_initrd` — optional; falls back to the built-in root.
8. `uefi_loader_find_efifb` — the graphics output framebuffer.
9. `invoke_kernel` — memory map, `prepare_fdt`, stop PCI, `exit_boot_services`,
   unregister the firmware console sink, invalidate caches, `log_reset()`,
   `mm_phy_map_reset()`, `mm_early_reset()`, then `efi_jump_kernel()`.

### The 111 KiB rule

Before `exit_boot_services` the only kernel allocator is that early pool over
`.setup.heap`. **Anything larger than a few kilobytes, and anything that has to
outlive boot services, must come from firmware pages**, not from the kernel
heap. This is what broke UEFI boot originally: a 2 MiB `memalign` out of a
111 KiB pool.

`uefi_loader_read_file(st, path, &size)` exists for this — it reads a whole file
off the boot volume into firmware pages and returns NULL on any failure.
`uefi_loader_proc_fdt` likewise allocates `FDT_SIZE` worth of `efi_loader_data`
pages up front and builds the tree directly into them.

### Where the device tree comes from

`find_fdt` tries, in order:

1. An explicit `dtb=<path>` on the command line — if that path will not load,
   it is an error, not a fallback.
2. The firmware configuration table (`gFdtTableGuid`).
3. `\dtb.dtb` on the boot volume.

If none produce a tree, `create_fdt` builds a minimal one from scratch. The
initrd location is then written into it as `linux,initrd-start` /
`linux,initrd-end`.

### Where the command line comes from

Firmware load options if present, otherwise `\cmdline.txt` on the boot volume
(`CMDLINE_DEFAULT_PATH`).

## Memory management

`kernel/mm/`.

- **Physical map** (`physical.c`) — `static memory_map phy_map[MEM_MAP_MAX]`,
  normalised by a **sweep-line** pass (`sweep_locked`, `mm_phy_map_normalize`),
  the same shape as Linux's `sanitize_e820_table`. Overlaps resolve by
  `mem_type_priority()`. Lookup is a binary search (`mm_lookup_phy_map_item`).
  This replaced an O(N³) doubly-linked-list merge with a one-pass O(N²).
- **Buddy allocator** — page-granular, with a `struct page` array (`mem_map`).
- **Slab** — `kmem_cache_*` on top of the buddy allocator.
- **vmalloc**, **address spaces**, demand paging, copy-on-write fork.
- `mm_protect_area` splits regions properly and rejects unmapped ranges.

### Panic inside the allocator deadlocks

`panic()` logs, logging allocates, allocating takes `page_lock`. So a `panic()`
raised while `page_lock` is held self-deadlocks and looks like a boot hang. The
page-poisoning checks work around this by recording into a `page_fault_report`
struct and panicking *after* unlocking. Poisoning is also limited to the first
256 bytes of a block, because poisoning whole blocks takes minutes under TCG.

## Tasks and scheduling

`kernel/task/`.

- **Priority run queues**: `static list_queue sched_ready[SCHED_PRIORITY_COUNT]`
  plus a `uint64_t sched_ready_map` bitmap, picked with `__builtin_ctzll`. O(1)
  enqueue, dequeue and pick, replacing an O(N) list scan.
- **Preemption on return to EL0 only.** The kernel itself stays
  non-preemptible. The tick comes from the ARM generic virtual timer (CNTV,
  INTID 27 = PPI 11) through a GICv2 driver.
- `task_set_priority` dequeues and requeues rather than mutating in place.
- `sched_check_stack` reports the observed guard value when it trips.
- **fork** copies the trap frame and marks the address space copy-on-write.
- **Signals** translate the native Linux ABI per architecture. AArch64 uses a
  real `rt_sigframe`, `uc_mcontext` at offset `0xB0`, a 32-byte
  `struct sigaction`, and the `mov x8,#139; svc #0` trampoline. ARMv7 uses the
  20-byte native sigaction layout, an ARM `rt_sigframe`, and the matching EABI
  syscall trampoline. The kernel keeps one internal action representation.

### PID 1 and userspace init

The first schedulable kernel task is `kernel_main`, created after scheduler
initialization and required to receive PID 1. It runs late self-tests, creates
the userspace `/init` child, starts it, and joins it for its whole lifetime.

This mirrors Linux's ownership rule without pretending userspace init itself is
PID 1 in this architecture. A normal `/init` exit causes
`panic("Attempted to kill init!")`. With `poweroff_after_test`, PID 1 passes
`--test`, accepts init's exit status, drains runnable children, and powers off.

The kernel never execs a shell. `user/kinit/main.c` either runs `ktest` in test
mode or supervises `getty`; getty acquires the controlling terminal and starts
the shell.

### Two architectural facts that caused real bugs

- **`ESR_EL1` is only valid for *synchronous* exceptions.** The vector used to
  read it unconditionally; on an IRQ it held whatever the last synchronous
  exception left there. Left unfixed, the first timer interrupt after any
  `svc` would re-execute that syscall.
- **`ELR_EL1`/`SPSR_EL1` are architectural state clobbered by any exception.**
  Returning to EL0 therefore has to mask DAIF first — an interrupt taken in that
  window destroys both. `arch_enter_user` and `arch_user_return` both open with
  `msr daifset, #0xf` and a comment saying why.

## Filesystems

`kernel/fs/`. A VFS with tmpfs, kifs, a cpio initramfs, devtmpfs, symbolic
links, special files, and pipes.

`struct file` is the open file description — there is no dentry cache — so
`dup` and `fork` semantics fall out for free.

**tmpfs directories** are hashed: each `tmpfs_node` carries a `hashmap by_name`
alongside the child list, with `dir_add`/`dir_del`/`dir_hash_build`/
`dir_hash_grow`. `readdir` keeps a cursor (`iter_index`, `iter_at`) so it
resumes instead of rescanning from the head each call.

### Special files and devtmpfs

`include/kernel/devtmpfs.h` exposes a registry keyed by device name and by
`(file_type, dev_t)`. Drivers call `devfs_register`; mounting devtmpfs over
`/dev` creates exactly those registered character/block nodes. Later
registrations are materialized immediately. Opening a special node binds its
file operations through the device number, including nodes made by `mknodat`
outside `/dev`.

The memory-device registrations provide Linux-compatible majors and minors for
`mem`, `null`, `zero`, `full`, and `kmsg`. `/dev/console` is a TTY node at 5:1.
Unregistered block nodes may exist and stat correctly, but opening them fails
because no driver can bind them.

Symlinks are a real VFS type. Resolution honors final-link rules including
`O_NOFOLLOW`, `O_PATH`, `AT_SYMLINK_NOFOLLOW`, and `readlinkat`.

## Driver subsystems

The committed subsystems on top of the base device model are documented in
[`09-driver-subsystems.md`](09-driver-subsystems.md): block, MTD, PCI/PCIe,
GPIO, pinctrl, I2C, SPI, USB, input, SCSI, AHCI, clk, regulator, VirtIO and
PMU, with AT24, W25Q and VirtIO I2C/SPI/GPIO drivers.

Three architectural points matter beyond that file.

**The generic FDT device registry is static and permanent.** Drivers register
through `REGISTER_DRIVER` into a linker table and devices come from the FDT
scan; there is no generic `device_unregister`. Several upper subsystems do
have scoped unregister/remove paths, including I2C, SPI, USB, input, SCSI,
VirtIO and MTD. That is lifecycle cleanup, not generic hotplug support.

**Providers and consumers meet through phandles.** clk, regulator, GPIO, and
pinctrl all resolve dependencies through the shared `of_parse_phandle_with_args`
family, then map the provider's `of_node` to a `device` and to that subsystem's
own object. A provider that has not registered yet returns `EPROBE_DEFER`, and
`device_probe_all` re-runs until a pass makes no progress.

**Bus-shaped subsystems keep their own registries.** `bus_driver` is only an
address translator, so PCI, I2C, SPI, USB and VirtIO carry their own binding
logic. VirtIO adds a transport-neutral layer: block and the auxiliary I2C/SPI/
GPIO drivers are reached through either supported transport as applicable.

The locking around all of this is the fragile part. `probe` runs with the
current device's lock held, so it must use a `_locked` accessor instead of
trying to acquire that same lock again. Provider lookups through the global
registry are allowed now that `device_probe_all()` does not hold `devs_lock`
across callbacks. See [`03-conventions.md`](03-conventions.md).

## TTY and console model

`kernel/tty/tty.c` contains terminal behavior, not hardware naming policy.
Each `serial_driver` publishes `name_prefix`, starting index, major, first
minor, and count:

- PL010/PL011: `ttyAMA0`, 204:64;
- NS16550 and BCM2835 auxiliary UART: `ttyS0`, 4:64;
- screen virtual console: `tty1` through `tty7`, major 4, minors 1-7.

The TTY core walks probed serial devices, groups compatible classes, assigns
indices, registers their nodes, and registers `console` against the first
physical console (falling back to the first usable serial backend). It must not
fabricate names for absent drivers; QEMU `virt` normally exposes `ttyAMA0`, not
`ttyS0`.

The TTY path implements canonical/raw termios behavior, process groups,
controlling-terminal ioctls, and window size. Standard descriptors prefer
`/dev/console` and retain the early pseudo-console only as a boot fallback.

## Timekeeping

The ARM generic timer supplies monotonic nanosecond-resolution time. The RTC
framework anchors a realtime base to that counter; QEMU `virt` is served by the
PL031 driver at its DT-described MMIO address. `clock_gettime` implements
`CLOCK_REALTIME`, `CLOCK_MONOTONIC`, and `CLOCK_BOOTTIME`.

Userspace libc supplies `time`, UTC calendar conversion,
`gmtime`/`localtime`, and asctime/ctime helpers. There is no timezone database,
so local time is UTC. Toolbox `date` builds formatting and deterministic
`--date=@EPOCH` on that layer; `uptime` combines realtime and boottime.

## Userspace shell and toolbox

The shell is split by responsibility under `user/sh/`: lexer, parser, list
grammar, expansion, redirection, execution, state/builtins, interactive input,
completion, and jobs. Its AST covers lists, pipelines, background execution,
subshells/groups, conditionals, loops, and `for`. Interactive jobs use process
groups and controlling-terminal handoff; `jobs`, `fg`, `bg`, and `wait` live in
`jobs.c`.

`user/toolbox/` is one static multi-call binary reached through initramfs
symlinks. `main.c` selects the applet, and `longopts.c` normalizes only long
options whose short behavior exists. Larger applets are split by function so
every source file stays at or below 300 lines.

## Logging

`kernel/kernel/log.c` is a **64 KiB static byte ring** (`log_ring`) with
monotonic `log_head`/`log_tail`/`log_flushed` offsets, `log_rec` records, and
padding records at wrap. API: `log_emit`, `log_emit_range`,
`log_reserve_locked`, `log_reset()`, `log_dropped_count()`,
`log_stored_bytes()`.

This replaced a linked list whose cost grew without bound: 3.9 → 5.9 ms per line
and still climbing, now a flat 0.46 ms.

Routine task creation/exit, ELF segment, archive, IRQ-statistics, and syscall
lifecycle messages are VERBOSE. Normal INFO/DEBUG boots hide them; the harness
has a dedicated `loglevel=8` boot to verify they still exist.

## Containers

`include/stdc/` + `libc/extend/`:

- `list` — the doubly-linked list the tree leans on heavily. Note
  `list_obj_add` is **O(N)** (walks to the tail) while `list_obj_insert` is
  O(1); both are documented as such now.
- `list_queue` — FIFO with a tail pointer, O(1) push/pop/remove/empty.
- `hashmap` — intrusive chained hash table, FNV-1a.

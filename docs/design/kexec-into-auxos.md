# Booting AuxOS from a running Android by kexec

Design date: 2026-12-01. Source baseline: `0600aa64b` (`feature/feat-android-kexec`).
Status: revision 3, for review by two non-author model families. Revision 1
(`385cc4842`) was reviewed by DeepSeek V4 Flash (appendix A). Revision 2
(`2fb9ae26b`) recorded the first jumps on the handheld (section 7) and was
reviewed by DeepSeek V4 Flash and GPT-6 Luna; appendices B and C answer
their nine and eight findings. Revision 3 describes the code through
`45a9245ac`. Its stages ran on a Qualcomm development kit (section 6.1) and on the handheld
(section 6.2), where P4 does not come up yet. DeepSeek V4 Flash reviewed
revision 3 up to `f1fbb452b`; appendix D answers its six findings.
Revision 4 (2026-12-02) adds the debug parameters `trigger`,
`keep_watchdog` and `skip_shutdown` (3.2) and AuxOS's own memory (3.5,
`a5f4be1e2`). It records the runs on a second Gunyah tablet, where AuxOS's
log comes back through the XBL minidump and a kexec'd AuxOS reaches
userspace (6.3), and the handheld's progress probes (6.4).

## 1. Problem

AuxOS is booted today by `fastboot boot` of a RAM boot image: the bootloader
(ABL) loads the kernel, the initramfs and the device tree, and jumps. That
needs a host, a USB cable and a bootloader session for every boot. The goal
is to start AuxOS from an Android that is already running on the device, RAM
only: no partition is written, and the next power cycle is Android again.

### 1.1 What the Android side offers (measured)

First target: a handheld running Android under Gunyah. Its running-kernel
properties and memory layout determine the handoff data.

- GKI `6.6.127-android15-8`, user build, SELinux enforcing, EL1 under the
  Gunyah hypervisor; 8 CPUs; 4K pages, 39-bit VA; `ARM64_SW_TTBR0_PAN`,
  `UNMAP_KERNEL_AT_EL0`, `CFI_CLANG`, `SHADOW_CALL_STACK`, `ARM64_PTR_AUTH`.
- No `CONFIG_KEXEC`/`KEXEC_FILE`. `CONFIG_MODULES`, `MODVERSIONS` and
  `MODULE_SIG` on, `MODULE_SIG_FORCE` off.
- Root: a KernelSU late-load (LKM) started through the vendor's "run a
  script as root" setting; gone at the next reboot.
- PSCI conduit: SMC (`/psci` `method = "smc"`), trapped by Gunyah.
- One watchdog: `qcom,gh-watchdog`, Gunyah's virtual watchdog (SMCCC vendor
  hyp calls over SMC: CONTROL `0x86000005`, PING `0x86000007`).
- `/sys/firmware/fdt` (the tree ABL passed to Android) is readable by root.
- ABL places a RAM-booted AuxOS kernel at physical `0xa8080000` and its
  initramfs at `0xb7fa2800`; Android's own kernel image sits at
  `0xa8010000`-`0xab61ffff`, and `0xb74c0000`-`0xb7ffffff` is reserved in
  Android (its initramfs).
- Android holds memory that it lends away: Gunyah's `qcrosvm` (trusted UI VM)
  uses all 68 MB of its static `trust_ui_vm_region`; the CMA areas that the
  tree describes only by size were placed by Android at runtime (for example
  `qseecom_region` at `0xdcc00000`, `linux,cma` at `0xf1400000`,
  `adsp_heap_region` at `0xef000000`), some in use. A lent page is gone
  from this VM's stage 2; touching it is a synchronous external abort.

## 2. Goals

1. From a rooted Android shell, one command boots a given AuxOS kernel image
   and initramfs with the device's own tree and a given command line.
2. RAM only: no partition, `misc`, slot or bootloader setting is written;
   the staged files live in tmpfs.
3. Android shuts down in order first (services stopped, file systems synced
   and unmounted, devices shut down), as for a reboot.
4. AuxOS starts as the arm64 boot protocol asks: primary CPU, MMU and caches
   off, interrupts masked, `x0` = the tree; every other CPU powered off
   through PSCI so AuxOS can start it with `CPU_ON`; timers stopped; the
   Gunyah watchdog off.
5. AuxOS never touches memory Android lent away.
6. Any failure before Android is shut down leaves Android running; any
   failure after it restarts the device into Android.

### 2.1 Non-goals

- A general `kexec_load`; returning to the same Android session.
- Devices without root or with module signature enforcement.
- Other handhelds: a second target is run through its own installer
  session and its own module build, not by this design's runner.

## 3. Pieces

```
tools/kexec-into-auxos/
	kexec-into-auxos-core.c                             the module: its state, init and exit
	kexec-into-auxos-stage.c                            staged pages, copy list, plan, segments, arming
	kexec-into-auxos-place.c                            where destinations and claimed RAM go
	kexec-into-auxos-netlink.c                          the generic netlink family
	kexec-into-auxos-jump.c                             shutting Android down, entering the trampoline
	kexec-into-auxos-scan.c                             the full-memory scan's page decisions
	kexec-into-auxos-bitmap.c                           the unusable-memory bitmap
	kexec-into-auxos-shared.c                           the list of memory the secure world may write
	kexec-into-auxos-late.c                             placing the ranges at the jump
	kexec-into-auxos-debug.c                            the survey parameters
	kexec-into-auxos-internal.h                         what those files share
	kexec-into-auxos.h, kexec-into-auxos-classify.h,
	kexec-into-auxos-tramp.S, Kbuild                    the module's ABI, rules, trampoline
	kexec-into-auxos-load.c                             the static loader: options and steps
	kexec-into-auxos-load-regions.c                     the tree's memory, reservations, Android's gaps
	kexec-into-auxos-load-tree.c                        /chosen, /memory and the bitmap room
	kexec-into-auxos-load-payload.c                     payload files, Image header, placements
	kexec-into-auxos-load.h, kexec-into-auxos-genl.c,
	kexec-into-auxos-genl.h (+ libfdt)                  what they share; the netlink client
	ksym-insmod.c                                       insmod without KernelSU
	kexec-file.c                                        kexec_file_load, for kernels with kexec
	hello-payload.S                                     the test payload
	build.sh                                            builds all of them
	build-gki.sh                                        the module once per KMI, in the DDK
	tests/host-test.sh                                  the loader's plans, on the host
	tests/shared-test.sh                                the list of shared memory, on the host
	tests/genl-test.c                                   the netlink family, on a device
agents/device-runners/run-kexec.sh, device-ksu-load.sh  the handheld runner
```

### 3.1 Building against the running kernel

The module is built out of tree against the public `android15-6.6` tree
(<https://github.com/aosp-mirror/kernel_common.git>, branch `android15-6.6`,
commit `e148935a1d48`, SUBLEVEL 111) with the device's `/proc/config.gz`
and `KERNELRELEASE=6.6.127-android15-8-maybe-dirty-4k`, so its vermagic
matches. The device runs 6.6.127; the branch's KMI is frozen, so `struct
module` and the structures the module uses keep their layout. The one local
change to that tree is `-Wno-error` in `tools/lib/bpf/Makefile` (a host
compiler warning).

One module also serves every kernel of the KMI: `build-gki.sh` builds it
once in the DDK container for the KMI (Ylarod's `ddk-min`, pinned by digest:
the GKI tree with `modules_prepare` done and clang-r510928), with neither the
device's config nor its release, and refuses a module whose `struct module`
size, `__versions` section or vermagic is not the KMI's. Its vermagic keeps
the tree's release (`6.6.127-4k-...`), which a `MODVERSIONS` kernel leaves out
of the compare because the module has a `__versions` section (empty: every
symbol is bound by kallsyms); `struct module` is the KMI's
(`.gnu.linkonce.this_module` 0x600 in `android15-6.6`). The same file loaded
on a 6.6.56 GKI (ran the jump into AuxOS) and on a 6.6.118 GKI (loaded,
planned a dry run, unloaded). A kernel of the KMI whose build inlined one of
the unexported functions fails the load cleanly (P1).

It is loaded with KernelSU's `ksud insmod`. ksuinit rewrites every undefined
symbol of the module to `SHN_ABS` with its kallsyms address
(`userspace/ksuinit/src/lib.rs:329-351` at KernelSU `6e2a78d`); the kernel's
`simplify_symbols()` leaves `SHN_ABS` alone and runs `resolve_symbol()` (and
its CRC check) only for `SHN_UNDEF`. The module's `__versions` section is
empty, so `check_modstruct_version()` finds no `module_layout` entry, warns
once and accepts (`kernel/module/version.c:49-51`). Every call into the
kernel is therefore a direct branch to an absolute address: no function
pointers, no CFI type checks, no `kallsyms_lookup_name` at run time.

### 3.2 The module's interface

The generic netlink family `kexec-auxos` (version 1; commands and
attributes in `kexec-into-auxos.h`; `GENL_NAMSIZ` leaves a family name 15
characters, too few for the full name). The loader carries a small client of
its own, so it stays static and needs no libnl.

Netlink commands:

- `PLAN`: declares every destination (one `DEST` nest each, in order: address 4K
  aligned, length) before any page is allocated; each inside one memblock memory
  region, none overlapping. A `DEST` without `START` has the module place it
  (3.4), clear of the `AVOID` ranges the loader passes and of every
  `/reserved-memory` placement; the reply gives each destination's address and
  any claimed RAM.
- `SEGMENT`: reads one declared destination's bytes from the file descriptor in
  `FD`, from offset 0 (the loader passes a memfd), into pages of the module's
  own, once; the rest of the destination (an Image's BSS) is copied from a zero
  page. Only a regular file is read (a memfd is one): a pipe, socket or device,
  which could block the read with the lock held, or a descriptor `kernel_read()`
  would warn about, is refused with `EBADF`.
- `ARM`: checks every destination filled, claims and checks every destination
  page (4.2), builds the trampoline, its identity table and an empty table,
  records the entry and tree addresses.
- `DISARM`: frees everything.
- `RESERVED`: returns the running kernel's `reserved_mem` placement of a
  `/reserved-memory` node by name; the name is at most 63 bytes, the range page
  aligned and not wrapping.
- `GET`: returns whether the module is idle, holds a plan or is armed
  (`kexec-into-auxos-load -s`).

Every command needs `CAP_SYS_ADMIN` of both the socket's opener and the
sender (`netlink_capable()`), so a passed socket does not hand out the
memory map; the family is in the initial network namespace only. Only the
socket a plan was declared through may send `SEGMENT` and `ARM`: the module
holds a reference to that socket and compares it, not its netlink port,
which `netlink_release()` frees before it notifies and another socket may
bind meanwhile. Only that socket's failed request (or a failed `PLAN` when
there is no plan) frees the plan, so another sender's bad request cannot
destroy it. Closing the socket a plan was declared through, before `ARM`,
frees that plan (`NETLINK_URELEASE`, for the orphaned owner only); an armed
plan stays until `DISARM` or rmmod. `DISARM` and `GET` are for any sender:
the loader that armed has exited when `-d` disarms. The
family runs its commands in parallel (`parallel_ops`) under the module's own
lock, so reading tens of MiB in `SEGMENT` does not hold the global genetlink
lock that other families share.

A staging page, entry-list page, trampoline page or page-table page that
lies inside a destination is set aside and another is allocated, so nothing
the trampoline reads is overwritten before it is read; all lie below 2^39.

Debug module parameters (revision 4), none needed for a normal jump:

- `trigger=CMD`: the reboot command that jumps (default `kexec-into-auxos`).
  `qcom_dload` makes Android's dload reboot notifier keep dump mode on, so a
  crash in AuxOS goes through XBL's dump path (6.3).
- `keep_watchdog=1`: the trampoline leaves the Gunyah watchdog on: a hang in
  AuxOS ends in a bite.
- `skip_shutdown=DRV,...`: clears the named platform drivers' shutdown hooks
  before `device_shutdown()`. `qcom_scm`'s sets download mode NODUMP and halts
  the SPMI PMIC arbiter; `msm_drm`'s turns the display off. The module warns at
  load which hooks the jump will skip.

### 3.3 The loader

The loader refuses bare `debug`, `verbose`, `nodebug`, and `noverbose` tokens,
including their `=` forms, and accepts `loglevel` only as an integer from 0 to
6. It also requires exactly one `qcom_ufs.readonly=1` token so Android never
mounts the source UFS writable while AuxOS inherits the device. Auto placement
requires either `-r` or `-R`; an unfiltered `/memory` handover is rejected.

`kexec-into-auxos-load -c CMDLINE IMAGE INITRAMFS` (as root):

1. Reads the running kernel's tree (`/sys/firmware/fdt`), the only tree it
   takes, and edits a copy:
   - `/chosen`: `bootargs` = CMDLINE plus the bootloader parameters AuxOS
     reads (`androidboot.serialno`, `androidboot.slot_suffix`,
     `msm_drm.dsi_display0`, `mem`, more with `-p`), from `/proc/cmdline` or
     `/proc/bootconfig`; `linux,initrd-start/end`. This boot's
     `kaslr-seed`, `rng-seed`, `linux,uefi-*`, `linux,elfcorehdr` and
     `linux,usable-memory*` are removed; the rest (`stdout-path` and the
     like) is the bootloader's description of the board and stays.
   - rtc0's node (its `device/of_node`) gets `auxos,rtc-reference` =
     <counter utc>: rtc0's `since_epoch` (a read-only PMIC counter, no
     offset) and `CLOCK_REALTIME` at the middle of that read. AuxOS's
     PM8xxx driver takes `utc - counter` as its offset. No reference, with
     an `rtc` line giving the reason, when the clock is before the build
     year, the read is slower than 100 ms three times, or the node has an
     offset of its own (`qcom,uefi-rtc-info`, an `offset` NVMEM cell).
   - Every `/reserved-memory` node without `reg` gets `reg` = Android's
     placement and loses `alloc-ranges`. The placement is the running
     kernel's own `reserved_mem` record, asked of the module
     (`RESERVED`, `of_reserved_mem_lookup()`). Without the
     module, the CMA debugfs entry `/sys/kernel/debug/cma/<node>/{base_pfn,count}`
     is used, which covers CMA pools only. The development kit's `dump_mem_region` is a
     plain dynamic carve-out that only the module's record places.
   - Every part of the tree's memory that Android's `/proc/iomem` does not
     list as System RAM and no reserved-memory `reg` covers gets a memory
     reservation: a dynamic `no-map` node was carved out of memory there
     (ramoops, debug_kinfo, mem_dump).
   - A dynamic node left with neither `reg` nor `no-map` (a plain carve-out,
     or a CMA pool whose debugfs entry is missing) could be anywhere in RAM:
     the loader refuses rather than let AuxOS place it anew.
2. Refuses while `/sys/kernel/debug/dma_buf/bufinfo` lists a secure-heap
   buffer (memory lent to the TZ right now).
3. Checks the whole arm64 Image header: magic; `image_size` nonzero and not
   below the file; little endian; 4K or unspecified page size; reserved flag
   bits and fields zero; Image address minus `text_offset` 2 MB aligned.
4. Places the payloads (3.4) and checks each whole extent against the tree's
   memory and every reservation (static, pinned and added). `-f`, for tests
   only, skips this step so that the module's checks alone decide.
5. Declares, streams and arms.

`/proc/iomem`'s indented `reserved` lines are not read. They are
memblock reservations of every kind: the kernel image, its memmap, the
bootloader's initramfs block, CMA. They do not mark dynamic placements, and
the payloads go into some of them on purpose (3.4). Dynamic placements
come from CMA (pinned), from holes in System RAM (`no-map`), or are refused.

`tests/host-test.sh` runs the loader on the host against a device-like fixture
(tree, iomem, CMA directory). It checks the placements, the hole
reservation, the CMA pin, the refusals, the `/chosen` edits and each header
check, and `-a auto`'s dry run and its `text_offset` rule (32 checks).

The jump itself is `setprop sys.powerctl reboot,kexec-into-auxos`: Android's init
stops services, syncs and unmounts, then calls `reboot(RESTART2,
"kexec-into-auxos")`.

### 3.4 Placement

| Payload | Destination | Why |
|---|---|---|
| Image | `0xa8200000`, `image_size` | 2 MB aligned (`text_offset` 0), inside Android's kernel image `0xa8010000`-`0xab61ffff` |
| initramfs | ends below `0xb8000000`, start 4K aligned | ABL's own placement, inside the bootloader's initramfs block |
| tree | the 2 MB block below the initramfs's | the same block; a separate pageblock, so the two allocator claims cannot collide |

Revision 2 used ABL's `0xa8080000`, which AuxOS tolerates but the boot
protocol does not allow for `text_offset` 0.

These fixed placements cannot be claimed on the handheld's long-running
Android (6.2): the Image block holds the running kernel's freed init pages,
reused since, and every other 36 MB window holds some page that cannot be
moved. `-a auto` is the handheld's mode:

- The module walks memory from the lowest address, in 4 MB aligned windows,
  for one whose pages are all free buddy pages of one zone, none in a CMA
  pageblock.
- The window must be clear of the other destinations, the loader's `avoid`
  list (the new tree's reservations, gaps included) and every
  `/reserved-memory` placement of the running kernel.
- It claims the window with `alloc_contig_range()`; a run that is free
  already needs no migration.
- The loader requires `text_offset` 0, writes the placed initramfs into
  `/chosen`, and checks the Image header and every range again at the placed
  addresses.
- `drop_caches` and `compact_memory` before arming bring the placements
  below 4 GB.

### 3.5 AuxOS's memory

Handing AuxOS Android's whole `/memory` is not safe on a Gunyah device:
Android lends ordinary RAM to TZ and other VMs at run time, and that RAM
stays in `/memory`. On the tablet (6.3), AuxOS took a synchronous external
abort 1.1 s in, while clearing such a page through its allocator (P5).

With `-r MB` (`a5f4be1e2`), AuxOS gets only RAM the running kernel can prove
it owns:

- After placing the destinations, `PLAN` claims free buddy runs with
  `alloc_contig_range()`, using the same tests as 3.4: whole free buddy
  blocks, no CMA pageblock, clear of the destinations, the `avoid` list and
  `/reserved-memory`.
- It takes windows of 64, 16 and 4 MiB, largest first, and below 4 GB first,
  because 32-bit DMA and the display's 23 MB coherent scanout need low
  memory. It stops at 32 runs.
- A free buddy page is never one lent away: lent pages are allocated pages.
- The claims join the destinations' claims, so a failure or `DISARM` frees
  them. At the jump they become AuxOS's.
- The loader replaces every memory node with one `/memory` holding those
  runs plus the destinations, sorted and merged. The tree's destination is
  planned with room for that.

`-r` claims leave little contiguous memory below 4 GB: the tablet's 23 MB
display scanout did not fit. With `-R` (`KEXEC_INTO_AUXOS_PLAN_FULL_MEM`), AuxOS
gets Android's /memory as it is, and a list of the pages it must not touch,
found at the jump:

- The loader keeps the tree's memory nodes and adds to /chosen the marker
  `auxiliaryos,kexec-handover` and a zeroed `auxiliaryos,unusable-memory`
  sized from the System RAM in /proc/iomem (a bit per page plus the header
  and table), and passes its offset with the tree's segment.
- After the ITS is retired and IRQs are off on CPU 0, the module walks
  System RAM. A page is usable when it is free in the buddy allocator, slab,
  a page table, vmalloc, a file page-cache folio whose reference count is
  only its cache, mappings and private data, an anonymous folio whose
  reference count is only its mappings (and the swap cache), or a clean
  shmem (tmpfs, memfd) folio held only by its cache and mappings: a
  display Android leaves running fetches from buffers it pinned, and
  those references keep such a folio out. No folio under writeback
  qualifies (an I/O may still read it), nor a shmem one in the swap cache.
  A dirty shmem folio does: tmpfs has no backing store, so nearly all are
  dirty, and with the other CPUs down and IRQs off no writeback can start
  (rejecting them kept 370 MiB more back after fragmentation). A pinned
  folio (a VMM's guest memory, a device import, a GEM object's pages)
  carries extra references and stays unusable, as do pages lent to
  another VM (allocated, not free) and any isolated pageblock. Of the
  reserved pages only the old kernel's image, the memory behind its
  struct page array (found by walking its page tables) and its dentry and
  inode hash tables (memblock tables only the old VFS reads; the whole pages
  inside them) and the tables of its own page tables (found by walking
  them; the linear map's PTE tables, mapped with pages, are 2 MiB per GiB)
  and its boot device tree (the unflattened nodes and properties, found by
  walking them and bounded by the unflatten end marker, and the flattened
  blob the bootloader passed; the module finds both before the scan, while
  it may still take locks) and the printk ring `log_buf_len=` sized at boot
  (text, descriptors and info records; the last message goes out before the
  scan; the descriptor ring only when its order matches the text's) are
  handed over:
  `PageReserved` proves neither owner nor that no device reaches a page.
  The decisions live in `kexec-into-auxos-classify.h`, which the host test builds.
- The destinations are claimed by the module and marked usable; the jump
  fails if one lies outside the bitmap's ranges. Everything else starts
  unusable, so a page of unknown state is never handed over.
- The bitmap: big-endian magic `AXUM`, version 2, granule, range count,
  CRC-32 over header, table and bits, then per range base and bit count,
  then the bits; a set bit is unusable, and a /memory page outside the
  ranges is unusable too. `jump()` cleans the staged page to PoC.
- `/chosen auxiliaryos,shared-memory` lists the memory the secure world may
  still write while AuxOS can access it: version 1, count, then a base and
  a length (0: unknown) per entry, big-endian. The module reads it at the
  jump from the drivers' own records: the buffers registered with the
  secure world, its log, and the memory shared with other VMs, which must
  be none. It assumes no driver's structure: each word of a record that is
  an address in RAM counts. When a record is missing or unreadable, or the
  room is too small, the version stays 0, the count says which record and
  why (`shared_why` in kexec-into-auxos-shared.c), and AuxOS takes no
  marked page back. The bitmap marks these pages either way.
- AuxOS reads it before anything maps or reserves RAM, a firmware RAM
  source included (the Qualcomm native one never runs after a handover:
  the firmware's boot tables describe a past boot). With the marker, a
  missing or invalid bitmap stops the boot. Early reservations, the boot
  page-table pool, dynamic /reserved-memory, the linear map (reserved and
  reusable entries too), the page allocator, reusable pools and AuxOS's
  own kexec placement all skip the unusable pages; they are never mapped,
  since memory lent to another VM faults even on a speculative fill.
- When no run holds the boot page tables or the page array, each takes one
  stretch of a RAM bank, unusable pages and all, as a single physical map
  entry, and fills its usable runs: a table per page, and the page array
  in chunks of 256 descriptors (35 KiB, which fits between pages kept one
  per 64 KiB). `utils/kexec-unusable-fixture.py` boots such a handover in
  QEMU (run-tests group `kexec-unusable`).
- PCI DMA stops at the shutdown, as on a kexec. `pci_device_shutdown()`
  clears bus mastering only under `kexec_in_progress`, which a GKI without
  kexec never sets. So a PCIe WLAN card kept writing received packets into
  RX buffers its driver had freed, and the scan handed them over as free
  pages.
  - A fill test in AuxOS found LAN broadcast packets in its files, with
    2 MiB and 64 KiB blocks alike.
  - The module wraps the PCI bus's shutdown to clear bus mastering after
    each driver's own shutdown, as `pci_device_shutdown()` does on a kexec.
    With Wi-Fi on, 11.5 GiB then read back intact (2026-12-04).

## 4. The jump

### 4.1 Where it hooks and in what order

A reboot notifier at the lowest priority runs last, inside
`kernel_restart_prepare()`. For the command `"kexec-into-auxos"` with an armed plan,
it finishes `kernel_restart_prepare()` and then does what `kernel_kexec()`
does after it (`kernel/reboot.c:85-91`, `kernel/kexec_core.c:1272-1284`).
It never returns:

1. `system_state = SYSTEM_RESTART`, `usermodehelper_disable()`,
   `device_shutdown()`.
2. `migrate_to_reboot_cpu()`, `syscore_shutdown()`.
3. `cpu_hotplug_enable()`, then `smp_shutdown_nonboot_cpus(self)`: under the
   CPU maps lock every other CPU goes down (PSCI `CPU_OFF` through Gunyah),
   and hotplug is disabled again, so none can come back. This is
   `machine_shutdown()`.
4. Require one online CPU: this one, CPU 0, with MPIDR Aff0 0 (AuxOS's entry
   refuses any other).
5. Check every destination page again (4.2).
6. Retire every GIC ITS (4.4).
7. `local_irq_disable()`, `local_daif_mask()`.
8. Clean to PoC every page the module holds; invalidate the trampoline page
   in the I-cache to PoU.
9. Install the identity table (4.3) and branch to the trampoline's physical
   address with an inline `br` (no indirect call, no CFI check).

Before step 1 nothing has happened: a reboot,kexec-into-auxos without an armed plan
returns, and Android restarts normally. From step 1 on Android is shut down,
so any failure calls `emergency_restart()` instead of returning, and
`device_shutdown()` and `syscore_shutdown()` never run twice. The module
parameter `fail_after_shutdown` takes that path right after step 2, to test it.

The notifier runs with the reboot notifier chain's lock held for reading. A
driver whose shutdown unregisters a reboot notifier would deadlock here.
None did in the jumps so far; the P2 re-run (section 6) repeats the check.

### 4.2 Destination checks

When arming, every destination page is one of two kinds:

- *claimed*: a page the allocator owns is taken with
  `alloc_contig_range()`, so nobody else holds or can get it until the jump.
- *a boot block*: a reserved page inside the running kernel's own image
  (`_text`-`_end`), or inside the bootloader's initramfs
  (`/chosen/linux,initrd-start/end`).

Any other reserved page is refused (`EADDRINUSE`): carveouts, Gunyah
regions and memory lent away. So is any destination that overlaps a
`/reserved-memory` placement of the running kernel, and any page in a CMA
pageblock: a free CMA page is not reserved, and it belongs to its pool. The
module enforces this whatever the loader passes. `PageReserved` alone proves
neither who owns a page nor that no device writes to it. Step 4.1.5 repeats
the check.

A remote processor keeps running across the jump inside its own carveout,
which is never a destination. Devices that DMA into Android's RAM were
stopped by `device_shutdown()`. A claimed page was free, so no device was
given it. A stale SMMU mapping of a freed page is a driver bug that this
design does not defend against.

### 4.3 The identity map

One page holds a level-1 table (4K granule, 39-bit VA, level 1 maps 1 GB
blocks) that maps the trampoline's 1 GB block as Normal memory, executable
at EL1, identity. The order follows `cpu_install_idmap()`:

1. An empty table goes into TTBR0. With hardware PAN, TTBR0 holds the last
   task's tables, not a reserved one.
2. The TLB is flushed.
3. `TCR_EL1.T0SZ` is set to 39 bits and `EPD0` cleared.
4. The identity table is installed and the TLB flushed again.

### 4.4 The trampoline

Position-independent, no stack:

1. Stop the virtual and physical timers (`CNTV_CTL_EL0`, `CNTP_CTL_EL0`)
   and interrupt group 1 at the CPU interface (`ICC_IGRPEN1_EL1`).
2. Write `SCTLR_EL1` = `0x30500800`, Linux's `INIT_SCTLR_EL1_MMU_OFF`: MMU,
   caches, WXN, big endian, every pointer authentication enable and BTI
   off. Read it back and require M, C, I, WXN, E0E, EE, EnIA, EnIB, EnDA,
   EnDB, BT0 and BT1 clear. RES1 bits may read back either way, so they are
   not compared. Then `ic iallu`.
3. For each entry: `dc civac` the destination page (stale lines of
   Android's must not be written back over the copy later), copy 4K.
4. `ic iallu`, `dsb sy`, `isb`.
5. Turn the Gunyah watchdog off (SMC `0x86000005`, argument 2). Success or
   `NOT_SUPPORTED` (no watchdog) goes on. AuxOS's driver sets the watchdog
   up again.
6. `x0` = tree, `x1`..`x3` = 0, branch to the Image.

Where the trampoline cannot go on (a wrong SCTLR, or any other SMC result),
it waits in WFI with interrupts masked. The watchdog, still on, then restarts
the device into Android.

The GIC handoff contract:

- *Distributor and redistributors:* AuxOS clears every SPI's enable,
  pending and active state, and every CPU's SGI/PPI state, at init
  (`drivers/soc/intc/gic-common.c`, `gic-v3/lifecycle.c`,
  `gic-v3/controller.c`).
- *LPIs:* a redistributor that keeps `EnableLPIs` set has its inherited
  `PROPBASER` and `PENDBASER` tables reserved before memory initialisation,
  then reused (`gic-v3/boot-memory.c`, `gic-v3/controller.c`).
- *ITS:* AuxOS's ITS driver disables the ITS, waits for Quiescent and
  installs its own tables when it probes (`gic-v3-its/tables.c`). Until
  then, an enabled ITS keeps reading Android's tables in memory that AuxOS
  is already reusing. Step 4.1.6 closes that window: it disables every
  `arm,gic-v3-its` and waits up to 1 s for `GITS_CTLR.Quiescent`, as
  Linux's `its_force_quiescent()`. An ITS that stays busy restarts the
  device. (The body of `9e80850a0` says AuxOS drives no ITS; that is wrong.)
- Group 1 is off at the CPU interface until AuxOS's GIC init turns it on.

## 5. Running it on the handheld

`run-kexec-80.sh NAME IMAGE INITRAMFS [CMDLINE]` from the host. The handheld
now hangs off the `.160` host; a `run-kexec-160.sh` port is needed first.

1. Android must be up; KernelSU is loaded if `su` does not work
   (a helper that drives the vendor setting over adb input), or the
   module is loaded with `ksym-insmod`.
2. The module, loader and payloads are streamed through `su` into
   `/tmp/kexec-into-auxos`. Before anything is loaded, `stat -f -c %T` must say
   `tmpfs`, and every file must match the host's SHA-256. Nothing is written
   to `/data`.
3. Before the jump, and again once Android is back, record the SHA-256 of
   `boot_a`, `boot_b`, `vbmeta_a`, `vbmeta_b`, `misc` and the current slot.
   The two records must match.
4. insmod, load, arm; `setprop sys.powerctl reboot,kexec-into-auxos`.
5. Observation without serial: the USB event times on the host. The USB
   disconnect marks `device_shutdown()`; the next enumeration's product
   tells Android (`18d1:4e11`), the bootloader or AuxOS (`1d6b:1040`).
6. Android must come back with `boot_completed=1` (through AuxOS's own warm
   return, or a PSCI reset, or the user's long press).

## 6. Tests

Everything from P1 on runs again on the exact revision 3 tip. The revision 2
runs (section 7) do not count for the new code.

| Stage | What | Pass |
|---|---|---|
| P0 | host: `tests/host-test.sh` | 32/32 (done on `45a9245ac`) |
| P1 | no jump: load, plan/stream/arm/disarm/rmmod, close-before-arm, `-f -a` refusals (`EADDRINUSE`/`EBUSY`/`ERANGE`) | each as stated |
| P2a | `fail_after_shutdown=1`, then reboot,kexec-into-auxos | the "emergency restart" line on the console or pstore; Android back; no jump |
| P2b | jump into `hello.Image` (turns the watchdog off, waits N s, PSCI reset) | the reset comes after N s, not at 30 s |
| P3 | on the device: `kexec-into-auxos-load -n -o tree.dtb` | the pins and gaps as on the host; no refusal; `/chosen` as 3.3 |
| P4 | jump into AuxOS | see below |

P4 must show all of the following:

- ADB on USB.
- Both displays lit.
- Touch and gamepad input events.
- UFS: HS link, every LUN, and remote-processor firmware loaded from UFS.
- `/proc/cmdline` carrying the bootloader parameters.
- The boot trace kept in ramoops or logfs.
- A warm return to Android.
- The partition and slot record (5.3) unchanged.

The second handheld (a 6.6.118 GKI) runs only after this, from its own
installer session, with its own module build. The run is the same P1-P4 with
the same record, and it waits for this revision's review.

### 6.1 Revision 3 on a Qualcomm development kit (2026-12-01)

A Qualcomm development kit runs Android's downstream `android15-6.6` kernel
(`6.6.127-android15-8-maybe-dirty-perf`, through ABL `fastboot boot`) into
an Arch root, with a serial console. The module was built from this tree
for that kernel. Logs are in the archived device test records.

- P1:
  - The module loads; every symbol resolves.
  - A plan arms and disarms.
  - `-f -a 0x880200000` (inside `dump_mem_region`): `destination page
    0x880200000 is reserved outside the boot blocks`, `EADDRINUSE`.
  - `-f -a 0xf0000000` (inside `linux,cma`): `EBUSY` from the claim.
  - Staging was in tmpfs.
- P3: the loader on the device first refused `dump_mem_region`, a dynamic
  carve-out without a CMA entry. With the module's `reserved_mem` lookup
  (`14bad5431`) it pins it at `[0x880200000, 0x885c00000)` with 11 CMA pools,
  and the dry run passes.
- P2a: `fail_after_shutdown=1`. The console shows `shutting Android down`,
  then `fail_after_shutdown set; emergency restart`, then the next XBL boot.
  There was no hang and no second shutdown.
- P4:
  - The console shows `shutting Android down`, then `entering AuxOS`.
  - AuxOS boots and starts its secondary CPU through PSCI `CPU_ON` (limited by
    `maxcpus=2`).
  - Its GIC and ITS drivers take over.
  - UFS comes up at HS-G4 with 6 LUNs, and adsp/cdsp firmware loads from UFS.
  - ramoops is present.

### 6.2 Revision 3 on the handheld (2026-12-01)

AuxOS image `293b48e29`; module and loader `f1fbb452b`. Payloads were fetched
over the handheld's own WiFi into tmpfs and checked by SHA-256. Logs:
the archived handheld test records.

- P1:
  - The module loads, and every symbol resolves.
  - `-f` refusals: `linux,cma` gives `EBUSY`, and an address outside memory
    gives `ERANGE`.
- P3: the dry run passes.
- Placement:
  - No fixed window could be claimed: the 3.4 Image block, `0xc0000000` and
    nine more candidates all failed with `EBUSY`. The Image block holds the
    running kernel's freed init pages, now in use. Every other 36 MB window of
    an Android up for hours holds some page that cannot be moved.
  - `-a auto` (`f1fbb452b`) has the module walk memory for runs that are
    already free and clear of the new tree's reservations, and claim them.
  - Arming then works. Without compaction the Image lands near
    `0x985000000`; after `drop_caches` and `compact_memory`, below 4 GB
    (`0xd3c00000`).
- P2a: `fail_after_shutdown=1`. USB drops 2 s after the trigger and Android is
  back 14 s later, with no AuxOS gadget: shutdown, then restart.
- P2b: `hello120.Image`, placed at `0x962c00000`. USB drops at the trigger and
  Android is back 136 s later: 120 s of payload plus the boot. So the
  trampoline on this handheld works end to end: shutdown, CPU and ITS
  retirement, SCTLR check, watchdog SMC and copy.
- P4 (twice; Image high, then below 4 GB): AuxOS does not come up.
  - Android is back 39-40 s after the trigger both times.
  - No AuxOS USB gadget appears, and the reset ends in Android, not fastboot.
    It looks like the watchdog AuxOS re-arms firing on an early hang, not a
    panic.
  - AuxOS's ramoops console sits at Android's `ramoops-region` placement.
    Android's own ramoops makes the whole region pmsg and rewrites it when it
    boots, so nothing of AuxOS's survives to be read back from Android.
  - The next step needs AuxOS's own output: the screen console
    (`bootlogo=0`), watched during a jump.
- The partition and slot record matched before and after all runs.

### 6.3 Revision 4 on a Gunyah tablet (2026-12-02)

The tablet runs an unlocked Android 15 GKI (`6.6.118-android15-8`) with `su`.
The module is built for its release; ksym-insmod reads `/proc/kallsyms`
with the caller's existing `CAP_SYSLOG`. A `kptr_restrict` of 2 hides the
addresses even from that, so both loaders set it to 1 while they read
`/proc/kallsyms` and back to 2 right after; other values stay as they are,
and a failed restore stops the load. A lock on the file keeps two loaders
apart. The loading thread takes no signal meanwhile, but SIGKILL, or a
signal another thread of the app takes, can still leave the value at 1.
Logs and tools are in the archived tablet test records.

**Log channel.**

- With dump mode on, a crash or watchdog bite makes XBL write a minidump to
  the `rawdump` partition (header `Raw_Dmp!`).
- Its section `md_lastkmsg.txt` is the ramoops console zone (`0xc200000c`),
  with the size the zone's header gives.
- It survives into Android and can be read with `dd` (read-only).
- AuxOS writes into that zone with `bootserial=/soc/qcom_ramoops`. Android's
  dload reboot notifier keeps dump mode only for the reboot command
  `qcom_dload`, hence `trigger=qcom_dload` plus `skip_shutdown=qcom_scm`.
- `watchdog_lockup_test=1 watchdog_lockup_after=N` ends even a healthy AuxOS
  in a bite, so every run leaves a log.
- A kernel with the kit line's always-ECC ramoops gives `md_lastkmsg` as
  (0, 0xc). That is fixed separately: ECC only with `ecc-size`.

**Runs** (tree: the live tree with the changes listed):

| Run | Change | AuxOS reached | Stopped at |
|---|---|---|---|
| P2 | apps/kgsl SMMU `qcom,skip-init` | 4.82 s | `gpi-dma@a00000` reusing context 5 with new tables while Android's GPI channels still run |
| P3 | + both `gpi-dma` disabled | 1.94 s | starting `remoteproc-adsp`, which Android left running |
| P4 | + spss/adsp/cdsp/soccp disabled | no bite, black screen, no USB | (hard reset, no log) |
| P5 | + forced lockup at 40 s | 1.1 s | SEA clearing a page Android had lent away (3.5) |
| P6 | + `-r 1024` | userspace, `login:` at ~40 s | display: 23 MB scanout >4 GB failed; USB: eUSB2 PHY deferred |
| P9 | `-r 1024`, low memory first | userspace | DSI dual-link start `EBUSY` after Android's display shutdown |
| P10 | + `skip_shutdown=msm_drm`, screen on | userspace | `qcom-mdss` probe `EBUSY` on the running display |

The SMMU handoff works: apps-smmu kept 95 firmware stream maps, kgsl 4. UFS
read-only discovery works on the first kexec boot.

**USB** (P20–P26, `-R`):

- The kernel must be built with `CONFIG_PHY_NXP_EUSB2`, which
  the platform's defconfig now sets. The tablet's eUSB2 PHY gets its
  repeater from an NXP part on a shared GENI I2C bus. Without that driver
  the PHY, and with it dwc3, stays deferred with no other sign.
- dwc3's `memory-region` reserves IOVA below 0x90000000 and from 0xf0000000
  up. Identity-mapped coherent and bulk buffers outside that window must take
  a translated address: "dma: avoid reserved IOVAs in coherent allocations"
  and the dwc3 bounce series.
- Open: fbdev's 23 MB framebuffer on the DSI controller, which has no
  IOMMU, needs a contiguous run below 4 GB with 32 MB alignment. Whether
  Android's low free blocks hold one varies by run ("display client attach
  failed: ENOMEM"). The console and window server do not depend on it.
- P26: AuxOS enumerates as its composite gadget, `adb shell` works from the
  host whose key is in the initramfs (`ADB_KEYS=`), and the desktop is up.
- Memory, 2026-12-03, `-R` with Android at about 3 GB free, 4.2 GB file cache
  and 1.5 GB anonymous memory, out of 10.9 GB:
  - P81 (free, file, slab and page-table pages): AuxOS gets 5.1 GiB.
  - P82 (also quiet anonymous folios): AuxOS gets 6.8 GiB.
  - P82 then wrote and read back 6.5 GiB through tmpfs and rootfs, leaving
    117 MB free, with no SEA or abort.
  - P85 scan statistics (MiB), of 11447 MiB of RAM:
    - Given: 6741 in 491 runs (free 4424, file 1072, anon 1061, slab 145).
    - Left out: CMA or isolated 628, and 1819 pages of other kinds.
    - About 2300 MiB more qualifies but shares a 2 MiB block with such a
      page.
  - Finer blocks, measured at the jump on a 15.5 GiB tablet, 2026-12-04:
    2 MiB gives 10.5 GiB in 533 runs, and 4 KiB gives 13.2 GiB in about
    20000 runs. The largest 600 runs of 64 KiB blocks hold 11149 MiB, and
    of 4 KiB blocks 11170 MiB: past 64 KiB the gain is in runs the reg has
    no slot for, so the scan uses 64 KiB blocks.
  - With them AuxOS got 11.4–11.5 GiB there, against 10.5 GiB with 2 MiB
    blocks; with Wi-Fi off, 10.5 GiB of it was written and read back
    intact.
  - With the hotplug list as well, AuxOS got 12.5 GiB. 12 GiB was written
    through tmpfs, which left 86 MB free, and 11.5 GiB of it read back
    intact.

### 6.4 Revision 4 on the handheld (2026-12-02)

This handheld keeps no DDR across any reset, so it has no RAM log channel:
pmsg markers vanished after an Android panic, a Gunyah bite and a NOC error,
even with dump mode full. Its firmware never entered the dump mode either.
Progress was read from reset timing instead:

- With SMMU skip-init and `skip_shutdown=qcom_scm`, `reboot_timeout=1`
  reset about 1 s after the jump.
- `reboot_timeout=8` ended in fastboot, through AuxOS's own reboot with the
  `bootloader` reason.
- AuxOS therefore runs its scheduler and drivers for at least 8 s there. The
  6.3 changes (GPI, remoteproc, `-r`) are next on this handheld.

## 7. What the jumps showed (2026-12-01)

These runs used revision 2's first module and payloads; none exercises the
revision 3 code (section 6 lists what has to run again). Times are from the
USB disconnect to the next enumeration (Android); an ordinary restart takes
about 17 s.

| Run | Payload | Gap | Reading |
|---|---|---|---|
| 1 | wait 60 s | 17 s | fell back: `remove_cpu()` failed with EBUSY after `migrate_to_reboot_cpu()` (fixed: step 4.1.2) |
| 2 | wait 60 s, pinging the watchdog | 47 s | jumped; reset at about 30 s, not by the payload |
| 3 | wait 10 s | 27 s | jumped, payload ran its 10 s and reset: the whole path works |
| 4 | turn the watchdog off, wait 60 s | 77 s | the 30 s reset was Gunyah's watchdog; turning it off works, a ping alone does not |

Android came back each time with `/data` cleanly unmounted (`fsck.f2fs:
checkpoint stop reason: shutdown`).

## 8. Risks

- AuxOS's display after Android's shutdown, not after ABL's splash.
  - After Android's msm_drm shutdown, the DSI start fails.
  - With msm_drm kept running, AuxOS's MDSS probe refuses the busy display.
  - Taking over the running display needs AuxOS display work (6.3).
- DMA engines and remote processors Android leaves running.
  - GPI channels hang the SoC once AuxOS gives their SMMU context new
    tables; they need a GPII stop, reset and dealloc first.
  - Restarting an ADSP that is still up hangs AuxOS.
  - Both are disabled in the tree for now (6.3).
- A page lent at run time from ordinary RAM is invisible to the loader. With
  `-r` AuxOS never sees such pages (3.5); without it they stay in
  `/memory`.
- Hardware state Android leaves inside a power domain that AuxOS turns on
  only after resetting the block survives the reset. The development kit's UFS PHY was one
  (fixed in AuxOS by `4e3e53ef0`); others may show at P4.
- Symbols the module calls without an export (`smp_shutdown_nonboot_cpus`,
  `__usermodehelper_disable`, `migrate_to_reboot_cpu`, ...) may be inlined
  away by LTO in another GKI build; the load then fails cleanly (P1).
- Why a watchdog ping without a fresh setup does not hold it off is not
  known; the design does not depend on it.

## Appendix A. Answers to DeepSeek V4 Flash, revision 1

1. *CPU offlining after `migrate_to_reboot_cpu()`.* Confirmed on the device
   (run 1). Fixed as `kernel_kexec()` does (4.1.2); the loop is checked and
   requires one online CPU, the current one.
2. *The fallback after shutdown is unsafe.* Accepted: from step 1 on, a
   failure calls `emergency_restart()`; nothing returns into the restart
   path (4.1).
3. *I-cache and TTBR0 order.* Accepted: `icache_inval_pou` on the
   trampoline page; `cpu_install_idmap()` order (4.3).
4. *Timers and GIC.* Accepted: timers and group 1 stopped in the
   trampoline (4.4); distributor, redistributors and ITS stay AuxOS's, as
   after ABL.
5. *DMA and SMMU.* Every destination page must be `PageReserved`, checked
   when arming and after `device_shutdown()` (4.2); no allocator page, hence
   no DMA buffer, is a destination. The remote processors' carveouts are
   reserved and pinned, never destinations.
6. *Watchdog.* Measured (runs 2 and 4) and handled: off in the trampoline,
   set up again by AuxOS (4.4.5).
7. *Dynamic reserved memory.* CMA nodes pinned at Android's placement,
   dynamic no-map placements reserved from `/proc/iomem`, whole extents
   checked (3.3); the Image's alignment follows ABL's (3.4).
8. *RAM only.* Staging is tmpfs only, hash-checked (5.2); the earlier
   no-jump test's files on `/data/local/tmp` were removed.
9. *Test plan.* Handheld stages and no-serial observation (5, 6, 7). A second
   handheld runs through its own installer session (2.1).

## Appendix B. Answers to DeepSeek V4 Flash, revision 2

1. *CPU hotplug safety.* Accepted. `smp_shutdown_nonboot_cpus()` under the
   CPU maps lock, which leaves hotplug disabled; then require one online CPU,
   CPU 0, MPIDR Aff0 0 (4.1.3-4; `e004a1b69`).
2. *Shutdown order.* Accepted. The notifier finishes
   `kernel_restart_prepare()` (restart state, usermode helpers,
   `device_shutdown()`) before `migrate_to_reboot_cpu()` and
   `syscore_shutdown()`, in `kernel_kexec()`'s order. `fail_after_shutdown`
   tests the emergency path after `syscore_shutdown()`: P2a (4.1;
   `e004a1b69`). The remaining risk, the notifier chain's lock, is stated
   in 4.1.
3. *TTBR0.* Accepted: an empty table in TTBR0 and a TLB flush before TCR
   changes (4.3; `9c6bcf99b`).
4. *PAC/BTI.* `2c5ccf996` already writes the exact `0x30500800`. Revision 3
   also reads back the bits that must be clear (4.4.2; `83972dcdf`).
5. *PageReserved.* Accepted. Only claimed pages and reserved pages in the
   two boot blocks are accepted (4.2; `bbe8a87af`). The negative ARM test
   is P1: `-f` into `linux,cma`.
6. *Dynamic no-map reservations.* Partly disputed. A `no-map` node is taken
   out of memblock memory, so it is a hole between System RAM lines, not a
   reserved child. `reserve_gaps()` keeps those holes; the handheld's live run
   found one (`0x9ffdff000`), and every other hole is a static `reg`.
   Reading the reserved children would reserve the kernel, its memmap and the
   initramfs block (the destinations). The real gap was a non-`no-map`
   dynamic node that is not CMA, or CMA without debugfs: now refused
   (3.3; `9d9767633`). `tests/host-test.sh` covers a preserved hole, the
   `b74c`/`b7e` placement and both refusals.
7. *The jumps predate the code.* Accepted: section 7 says so, and section 6
   lists P1-P4 to run again on the tip.
8. *Test plan.* Accepted:
   - tmpfs check, partition and slot record (5.2-5.3);
   - display, input, UFS and ramoops/logfs checks at P4;
   - the emergency test (P2a) and the negative ARM test (P1);
   - the second handheld after this review (6).
9. *Release leaks the plan.* Accepted: closing the plan's file before `ARM`
   frees it (3.2; `0b101f281`).

## Appendix C. Answers to GPT-6 Luna, revision 2

1. *CPU shutdown race.* As B1.
2. *Reboot hook phase.* As B2.
3. *Final CPU and interrupt state.*
   - SCTLR as B4.
   - The watchdog SMC result is checked: success or `NOT_SUPPORTED` goes on;
     anything else waits for the watchdog (4.4.5; `83972dcdf`).
   - GIC contract (4.4): distributor and redistributors are reset by AuxOS,
     and inherited LPI tables are reserved and reused. Every ITS is disabled
     and must report Quiescent before the jump (`9e80850a0`).
4. *PageReserved.* As B5. Quiescing devices is `device_shutdown()`'s job,
   plus the ITS retirement. Remote processors keep running in carveouts that
   are never destinations. The SMMU limit is stated in 4.2.
5. *Dynamic reservations.* As B6. Unknown dynamic placements now fail
   closed.
6. *DT and command-line handoff.*
   - `e49e35f3c` carries the bootloader parameters AuxOS reads (serial
     number, slot suffix, display, memory size; more with `-p`).
   - `/chosen` keeps the board description (`stdout-path` and the like) and
     loses every host-only property: seeds, EFI pointers, crash-kernel
     ranges (3.3; `9d9767633`).
   - P4 checks the result on the device: `/proc/cmdline`, and firmware
     loaded from UFS.
7. *Image validation and tail.* Accepted:
   - the whole header is checked;
   - the Image moves to a 2 MB aligned `0xa8200000`;
   - the module copies the rest of every destination from a zero page
     (3.2-3.4; `0490425b8`).
8. *Evidence and test plan.* As B7 and B8.

## Appendix D. Answers to DeepSeek V4 Flash, revision 3

1. *Free CMA and reserved pages.* Accepted (`487047c4f`).
   - Fixed and placed destinations now refuse any overlap with a
     `/reserved-memory` placement of the running kernel, static or dynamic,
     read by the module itself.
   - They also refuse any page in a CMA pageblock.
   - Auto placement no longer depends on the loader's `avoid` list for
     safety: that list adds the new tree's own reservations on top.
2. *Image and auto placement validation.* Partly accepted (`45a9245ac`).
   - `-a auto` requires `text_offset` 0 up front, and checks the header
     again at the placed address.
   - Flag bit 3 is not reserved: it is the boot protocol's physical-placement
     bit (`Documentation/arch/arm64/booting.rst`), and either value is
     valid. Only bits 4-63 are reserved, and those are checked.
   - `res5` is not required to be zero: the protocol documents it as the
     PE/COFF header offset, which an EFI-stub Image fills in.
   - `image_size` counts from the load address, after `text_offset`, so it
     has no relation to `text_offset` to enforce.
3. *`RESERVED`.* Accepted (`487047c4f`, `45a9245ac`).
   - Every ioctl needs `CAP_SYS_ADMIN`.
   - The name must be terminated.
   - The module refuses an unaligned or wrapping range, and the loader checks
     the range again before writing it into the tree.
4. *An unrelated file destroys the plan.* Accepted (`487047c4f`).
   - `SEGMENT` and `ARM` come only from the plan's file.
   - A failure frees the plan only when it came from that file, or from a
     `PLAN` while there is none.
5. *The design is stale.* Accepted. The status line, 3.2, 3.4 and 4.2
   describe the current code; the host test count is 32. The handheld runs
   are in 6.2.
6. *`d623451a2` has a seven-line body.* Accepted. It is an older commit on
   this branch; fixing the body means rewriting the commits after it, which
   waits for the main session's word on rewriting this branch.

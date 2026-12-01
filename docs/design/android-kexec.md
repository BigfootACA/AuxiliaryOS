# Booting AuxOS from a running Android by kexec

Design date: 2026-12-01. Source baseline: `0600aa64b` (`feature/feat-android-kexec`).
Status: revision 2, for review by two non-author model families. Revision 1
(`385cc4842`) was reviewed by DeepSeek V4 Flash; appendix A answers its nine
findings. Revision 2 records the first jumps on the handheld (section 7),
which drove most of the changes.

## 1. Problem

AuxOS is booted today by `fastboot boot` of a RAM boot image: the bootloader
(ABL) loads the kernel, the initramfs and the device tree, and jumps. That
needs a host, a USB cable and a bootloader session for every boot. The goal
is to start AuxOS from an Android that is already running on the device, RAM
only: no partition is written, and the next power cycle is Android again.

### 1.1 What the Android side offers (measured)

First target: a handheld on a QCS7790 SoC (evidence under
`agents/qcs7790/`: `ro-android-kexec-facts-20261201.txt`,
`ro-android-kexec-root-facts-20261201.txt`,
`ro-android-kexec-memory-20261201.txt`,
`ro-android-kexec-reserved-20261201.txt`).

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
utils/android-kexec/
	auxkexec.c, auxkexec.h, auxkexec-tramp.S, Kbuild   the module
	auxkexec-load.c (+ libfdt)                          the static loader
	hello-payload.S                                     the test payload
	build.sh                                            builds all of them
agents/qcs7790/run-kexec-80.sh, duo-ksu-load.sh         the handheld runner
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

`/dev/auxkexec` (misc, mode 0600):

| ioctl | Does |
|---|---|
| `PLAN` | declares every destination (address 4K aligned, length) before any page is allocated; each inside one memblock memory region, none overlapping |
| `SEGMENT` | copies one declared destination's bytes into pages of the module's own, once |
| `ARM` | checks every destination filled and every destination page reserved (4.2), builds the trampoline and its identity table, records the entry and tree addresses |
| `DISARM` | frees everything |

A staging page, entry-list page, trampoline page or page-table page that
lies inside a destination is set aside and another is allocated, so nothing
the trampoline reads is overwritten before it is read; all lie below 2^39.

### 3.3 The loader

`auxkexec-load -c CMDLINE IMAGE INITRAMFS` (as root):

1. Reads `/sys/firmware/fdt` and edits a copy:
   - `/chosen`: `bootargs`, `linux,initrd-start/end`; `kaslr-seed` and
     `rng-seed` removed.
   - Every `/reserved-memory` node without `reg` that a CMA area of that name
     backs gets `reg` = Android's placement (from
     `/sys/kernel/debug/cma/<node>/{base_pfn,count}`) and loses
     `alloc-ranges`. AuxOS then reserves exactly what Android reserved.
   - Every part of the tree's memory that Android's `/proc/iomem` does not
     list as System RAM and no reserved-memory `reg` covers (a dynamic no-map
     placement: ramoops, debug_kinfo, mem_dump) gets a memory reservation.
2. Refuses while `/sys/kernel/debug/dma_buf/bufinfo` lists a secure-heap
   buffer (memory lent to the TZ right now).
3. Places the payloads as ABL does (3.4), checks each whole extent against
   the tree's memory and every reservation (static, pinned and added), and
   checks the Image header (`ARM\x64`, `image_size`).
4. Declares, streams and arms.

The jump itself is `setprop sys.powerctl reboot,auxkexec`: Android's init
stops services, syncs and unmounts, then calls `reboot(RESTART2,
"auxkexec")`.

### 3.4 Placement

| Payload | Destination | Why |
|---|---|---|
| Image | `0xa8080000`, `image_size` reserved | ABL's own placement for AuxOS (not 2 MB aligned; AuxOS boots from it today) |
| initramfs | ends below `0xb8000000`, start 4K aligned | ABL's own placement; within 1 GiB of the Image |
| tree | 2 MB aligned, below the initramfs | a free part of the same reserved block |

All three lie in Android's kernel image or its reserved initramfs block, so
every destination page is `PageReserved` in Android (4.2).

## 4. The jump

### 4.1 Where it hooks and in what order

A reboot notifier at the lowest priority runs after every other notifier,
inside `kernel_restart_prepare()`. For the command `"auxkexec"` with an
armed plan it does what `kernel_kexec()` does and never returns:

1. `migrate_to_reboot_cpu()`, `device_shutdown()`, `syscore_shutdown()`.
2. `cpu_hotplug_enable()`: `migrate_to_reboot_cpu()` disabled hotplug, and
   `kernel_kexec()` enables it again at the same point
   (`kernel/kexec_core.c:1276-1284`). Nothing else runs after this but the
   steps below.
3. `remove_cpu()` for every other online CPU (PSCI `CPU_OFF` through
   Gunyah), then require exactly one online CPU, the current one.
4. Check every destination page again (4.2).
5. `local_irq_disable()`, `local_daif_mask()`.
6. Clean to PoC every page the module holds; invalidate the trampoline page
   in the I-cache to PoU.
7. Install the identity table (4.3) and branch to the trampoline's physical
   address with an inline `br` (no indirect call, no CFI check).

Before step 1 nothing has happened: a reboot,auxkexec without an armed plan
returns and Android restarts normally. From step 1 on Android is shut down:
any failure calls `emergency_restart()` instead of returning, so
`device_shutdown()` and `syscore_shutdown()` never run twice.

### 4.2 Destination checks

When arming and again in step 4: every destination page has a valid
`struct page` that is `PageReserved` (the kernel image or a memblock
reservation). A page the allocator handed out could be a live DMA buffer of
a device whose shutdown did not stop it; a reserved page is never one.

### 4.3 The identity map

One page holds a level-1 table (4K granule, 39-bit VA, level 1 maps 1 GB
blocks) that maps the trampoline's 1 GB block as Normal memory, executable
at EL1, identity. As `cpu_install_idmap()`: TTBR0 still holds the reserved
table (TTBR0 PAN), the TLB is flushed, `TCR_EL1.T0SZ` set to 39 bits and
`EPD0` cleared, then the table installed and the TLB flushed again.

### 4.4 The trampoline

Position-independent, no stack:

1. Stop the virtual and physical timers (`CNTV_CTL_EL0`, `CNTP_CTL_EL0`)
   and interrupt group 1 at the CPU interface (`ICC_IGRPEN1_EL1`).
2. Turn the MMU and caches off (clear `SCTLR_EL1.M`, `C`, `I`; pointer
   authentication and BTI enables go with the MMU), `ic iallu`.
3. For each entry: `dc civac` the destination page (stale lines of
   Android's must not be written back over the copy later), copy 4K.
4. `ic iallu`, `dsb sy`, `isb`.
5. Turn the Gunyah watchdog off (SMC `0x86000005`, argument 2). AuxOS's
   driver sets it up again (disable, set time, enable).
6. `x0` = tree, `x1`..`x3` = 0, branch to the Image.

The GIC distributor, redistributors and ITS are left to AuxOS, which
reinitialises them and keeps the inherited LPI tables reserved, as after
ABL; with group 1 off and the timers stopped nothing is signalled before.

## 5. Running it on the handheld

`run-kexec-80.sh NAME IMAGE INITRAMFS [CMDLINE]` from the host:

1. Android must be up; KernelSU is loaded if `su` does not work
   (`duo-ksu-load.sh`, driving the vendor setting over adb input).
2. The module, loader and payloads are streamed through `su` into Android's
   `/tmp` (tmpfs) and checked against the host's SHA-256. Nothing is
   written to `/data`.
3. insmod, load, arm; `setprop sys.powerctl reboot,auxkexec`.
4. Observation without serial: the USB event times on the host. The USB
   disconnect marks `device_shutdown()`; the next enumeration's product
   tells Android (`18d1:4e11`), the bootloader or AuxOS (`1d6b:1040`).
5. Android must come back with `boot_completed=1` (through AuxOS's own warm
   return, or a PSCI reset, or the user's long press).

## 6. Tests

| Stage | What | Pass |
|---|---|---|
| P1 | no jump: insmod, plan, stream, arm, disarm, rmmod; refused plans | done 2026-12-01, all as expected |
| P2 | jump into `hello.Image` (waits N s, PSCI reset) | done, section 7 |
| P3 | host: loader edits (pins, gaps, chosen) on the live tree | `fdtget` on `-o` output |
| P4 | jump into AuxOS | AuxOS ADB on USB, then warm return to Android |

## 7. What the jumps showed (2026-12-01)

Times are from the USB disconnect to the next enumeration (Android); an
ordinary restart takes about 17 s.

| Run | Payload | Gap | Reading |
|---|---|---|---|
| 1 | wait 60 s | 17 s | fell back: `remove_cpu()` failed with EBUSY after `migrate_to_reboot_cpu()` (fixed: step 4.1.2) |
| 2 | wait 60 s, pinging the watchdog | 47 s | jumped; reset at about 30 s, not by the payload |
| 3 | wait 10 s | 27 s | jumped, payload ran its 10 s and reset: the whole path works |
| 4 | turn the watchdog off, wait 60 s | 77 s | the 30 s reset was Gunyah's watchdog; turning it off works, a ping alone does not |

Android came back each time with `/data` cleanly unmounted (`fsck.f2fs:
checkpoint stop reason: shutdown`).

## 8. Risks

- AuxOS's display bring-up after Android's shutdown, not after ABL's
  splash: seen at P4.
- A lent page outside CMA and the secure heaps (another `mem_buf` lender)
  would not be pinned; the loader's checks cover what this Android lends.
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
9. *Test plan.* Duo stages and no-serial observation (5, 6, 7). A second
   handheld runs through its own installer session (2.1).

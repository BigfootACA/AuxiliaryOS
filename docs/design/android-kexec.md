# Booting AuxOS from a running Android by kexec

Design date: 2026-12-01. Source baseline: `0600aa64b` (`feature/feat-android-kexec`).
Status: revision 1, for review by two non-author model families.

## 1. Problem

AuxOS is booted today by `fastboot boot` of a RAM boot image: the bootloader
(ABL) loads the kernel, the initramfs and the device tree, and jumps. That
needs a host, a USB cable and an unlocked bootloader session for every boot.
The goal is to start AuxOS from an Android that is already running on the
device, RAM only: no partition is written, and the next power cycle is
Android again.

### 1.1 What the Android side offers (measured)

On the first target, a handheld on a QCS7790 SoC (evidence:
`agents/qcs7790/ro-android-kexec-facts-20261201.txt` and
`ro-android-kexec-root-facts-20261201.txt`):

- Kernel: GKI `6.6.127-android15-8`, user build, SELinux enforcing, running
  at EL1 under the Gunyah hypervisor; 8 CPUs; 4K pages, 39-bit VA.
- `CONFIG_KEXEC` and `CONFIG_KEXEC_FILE` are off: no `kexec_load`, no
  `machine_kexec`, no `cpu_soft_restart`.
- `CONFIG_MODULES=y`, `CONFIG_MODVERSIONS=y`, `CONFIG_MODULE_SIG=y` without
  `MODULE_SIG_FORCE`. `CONFIG_CFI_CLANG`, `CONFIG_SHADOW_CALL_STACK` and
  `CONFIG_ARM64_PTR_AUTH` are on. `CONFIG_HIBERNATION=y`.
- Root comes from a KernelSU late-load (LKM mode), started from the vendor's
  "run a script as root" setting; it lasts until the next reboot. Its `ksud
  insmod` loads a module and resolves every undefined symbol through
  kallsyms, so a module can call kernel functions that are not exported.
- Present in kallsyms: `register_reboot_notifier` family, `kernel_restart`,
  `kernel_restart_prepare`, `migrate_to_reboot_cpu`, `device_shutdown`,
  `syscore_shutdown`, `remove_cpu`, `freeze_secondary_cpus`,
  `cpu_hotplug_disable`, `dcache_clean_inval_poc`, `icache_inval_pou`,
  `caches_clean_inval_pou`, `kallsyms_lookup_name`, `memstart_addr`,
  `kimage_voffset`.
- `/sys/firmware/fdt` (the tree ABL passed to Android) is readable by root.
- ABL places a RAM-booted AuxOS kernel at physical `0xa8080000` and its
  initramfs at `0xb7fa2800` (AuxOS boot log, `boot-f4ac46893/v2`); Android's
  own kernel sits at `0xa8010000`.

## 2. Goals

1. From a rooted Android shell, one command boots a given AuxOS kernel image
   and initramfs with the device's own tree (`/sys/firmware/fdt`) and a given
   command line.
2. RAM only. No partition, `misc`, slot, or bootloader setting is written.
3. Android shuts down in order first (services stopped, file systems synced
   and unmounted, devices shut down), as for a reboot.
4. AuxOS starts as the arm64 boot protocol requires: primary CPU, MMU and
   D-cache off, interrupts masked, `x0` = the tree's physical address, every
   other CPU powered off through PSCI so AuxOS can start it with `CPU_ON`.
5. No change to AuxOS itself is needed for the first target; anything AuxOS
   assumes from ABL that Android's shutdown takes away is found and listed
   (section 6).

### 2.1 Non-goals

- A general `kexec_load` replacement or a second Android kernel.
- Returning from AuxOS to the same Android session.
- Devices without root, or with module signature enforcement.

## 3. Pieces

```
utils/android-kexec/
	auxkexec.c        kernel module, built against the device's GKI tree
	auxkexec-load.sh  Android-side loader (runs as root)
	host-push.sh      host helper: push the files, load KernelSU, run the loader
```

### 3.1 The module

`auxkexec.ko` is built out of tree against the GKI source of the running
kernel's branch, with the device's `/proc/config.gz`, and with
`KERNELRELEASE` set to the running release so its vermagic matches. It is
loaded with `ksud insmod`, which resolves every symbol it uses through
kallsyms; it uses no exported-symbol CRCs.

It exposes one misc device, `/dev/auxkexec`, root only:

- `write()` streams the three payloads, each preceded by a small header
  (kind, length, destination physical address). The module copies them into
  pages it allocates with `alloc_page(GFP_KERNEL)`; it keeps a list of
  (source page, destination address) entries.
- `ioctl(ARM)` checks the plan (section 4.2) and arms a reboot notifier.
- `ioctl(DISARM)` or closing without arming frees everything.

### 3.2 The loader

`auxkexec-load.sh IMAGE INITRAMFS CMDLINE`:

1. Reads `/sys/firmware/fdt` and writes a copy whose `/chosen` has
   `bootargs` = CMDLINE, `linux,initrd-start`/`linux,initrd-end` = the
   initramfs's destination, and no `kaslr-seed` or `rng-seed` left from ABL's
   pass to Android (AuxOS reads its own). The edit uses a small helper
   binary built with libfdt (`fdtput`-like), or `fdtput` itself if present.
2. Checks the Image header (`ARM\x64` magic at 0x38, `text_offset`,
   `image_size`, flags).
3. Streams the three payloads to `/dev/auxkexec` and arms it.
4. Runs `setprop sys.powerctl reboot,auxkexec`. Android's init stops
   services, syncs and unmounts, then calls `reboot(RESTART2, "auxkexec")`.

### 3.3 Placement

Destinations follow ABL's own layout, which AuxOS is known to boot from:

| Payload | Destination | Check |
|---|---|---|
| Image | `0xa8080000`, `image_size` bytes reserved | inside one `memory` range of the tree, outside every `/memreserve/` and `reserved-memory` region |
| initramfs | ends below `0xb8000000`, start 4K aligned | same |
| tree | 2 MB aligned, below the initramfs, at most 2 MB | same |

The loader computes them from the tree and passes them; the module checks
them again (section 4.2). Overlap with the running Android kernel is fine:
the copy happens after Android is gone.

## 4. The jump

### 4.1 Where it hooks

The module registers a reboot notifier at the lowest priority, so it runs
after every other notifier, inside `kernel_restart_prepare()`. When the
command is `"auxkexec"` and the plan is armed, it does not return. It then
mirrors Linux's `kernel_kexec()` for `KEXEC_JUMP`-less kexec:

1. `migrate_to_reboot_cpu()`.
2. `device_shutdown()` (Android's `kernel_restart_prepare` would call it
   right after the notifiers; calling it here keeps the order).
3. `syscore_shutdown()`.
4. Power off every other CPU through hotplug (`remove_cpu()` for each online
   CPU but this one), which ends in PSCI `CPU_OFF` through the hypervisor.
   Hotplug still works here: interrupts are on and the scheduler runs.
5. `local_irq_disable()`, `local_daif_mask()`.
6. Clean to PoC (`dcache_clean_inval_poc`) every staging page, the entry
   list, the trampoline and its page table.
7. Switch `TTBR0_EL1` to the trampoline's identity page table and branch to
   the trampoline's physical address.

If a step before 7 fails (a CPU will not go down), the notifier logs it and
returns, so the normal restart continues: the device reboots into Android.

### 4.2 Checks before arming

- The three destinations are page aligned (the Image 4K, the tree 8 bytes),
  do not overlap one another, lie inside the tree's memory, and avoid every
  reserved region.
- No staging page, entry-list page, trampoline page or page-table page lies
  inside a destination range: such a page would be overwritten before it is
  read. A page that does is kept aside and another is allocated; the kept
  pages are freed after allocation ends.
- The trampoline's physical page lies below 2^39 so a 39-bit identity map
  reaches it.

### 4.3 The identity map

The module allocates one page for a level-1 table (4K granule, 39-bit VA:
level 1 maps 1 GB blocks) and maps the 1 GB block that holds the trampoline
as Normal memory, executable, identity (VA = PA). `TCR_EL1.T0SZ` is already
25 for 39-bit user space and `EPD0` is clear, so only `TTBR0_EL1` changes;
`tlbi vmalle1`, `dsb`, `isb` follow.

### 4.4 The trampoline

Position-independent assembly copied into its own page:

1. Turn the MMU and caches off: clear `SCTLR_EL1.M`, `C`, `I` (keep RES1
   bits; pointer authentication and BTI enables go with it), `isb`.
2. For each entry: copy one 4K page from source to destination, or, for a
   destination entry, move the write pointer.
3. `ic iallu`, `dsb sy`, `isb`.
4. `x0` = tree address, `x1`..`x3` = 0, branch to the Image's address.

Interrupts stay masked. The trampoline uses no stack.

## 5. Tests

- Host: the loader's tree edit (bootargs, initrd properties, seeds removed)
  and placement against the live tree, with `fdtget` reads.
- Module, on the device with root, without jumping: load, stream, arm, read
  the plan back through `dmesg`, disarm, unload; then load, stream, arm and
  `DISARM` with a destination that overlaps a reserved region (refused).
- The jump: one boot on the handheld through the existing lock and evidence
  flow. Success is AuxOS's ADB on USB with the same checks as a RAM boot
  (version, cmdline, both displays, input), then the usual warm return to
  Android with `boot_completed=1`.

## 6. Risks and open questions

- ABL leaves the display lit with its splash; after Android's shutdown the
  panels may be off. AuxOS's display bring-up must not depend on ABL's
  state; the first jump shows whether it does.
- Remote processors (modem, ADSP, CDSP, WPSS) keep running through an
  Android reboot only until their drivers' shutdown; AuxOS starts them
  itself, as after ABL.
- The SMMU contexts Android programmed are reset by AuxOS's SMMU driver, as
  after ABL. A device that keeps DMA running after `device_shutdown()` could
  write into a destination; the remote processors write only into their
  reserved carveouts.
- Gunyah may refuse `CPU_OFF` for the CPU that runs a VM vCPU; Android's
  Gunyah VMs must be stopped first (DroidVM is not running during this).
- The module is built against the public `android15-6.6` tree at 6.6.111
  while the device runs 6.6.127. The branch's KMI is frozen, so `struct
  module` and the structures the module touches keep their layout; a test
  module built this way (vermagic `6.6.127-android15-8-maybe-dirty-4k SMP
  preempt mod_unload modversions aarch64`) loaded with `ksud insmod`, called
  the unexported `remove_cpu` at its kallsyms address, and unloaded
  (2026-12-01). No CRCs were needed.

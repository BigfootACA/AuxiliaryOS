# Project overview

## What this is

AuxiliaryOS is an ARM32/ARM64 hobby kernel. It is freestanding, carries its own
kernel and userspace C libraries, is written in GNU C23, and is cross-compiled
with `arm-none-eabi-` or `aarch64-linux-gnu-`. The primary test platform is
QEMU's `virt` machine.

It currently has:

- a buddy allocator, slab caches, vmalloc, demand paging, and copy-on-write;
- an SMP priority scheduler with user-mode time slicing;
- Linux-style native syscalls, signals, process groups, pipes, and ELF exec;
- VFS, tmpfs, cpio initramfs, kifs, devtmpfs, symbolic links, and special files;
- driver-described serial/virtual TTYs and `/dev/console`;
- PL031 realtime plus generic-timer monotonic/boottime clocks;
- a userspace init, getty, POSIX-style shell, and BusyBox-style toolbox;
- native ARM/ARM64 Linux boot paths and UEFI entry support.

Original author: BigfootACA <bigfoot@classfun.cn>. License:
LGPL-3.0-or-later. New source files need the existing copyright/SPDX header.

## Layout

```
include/                 public and internal headers
  stdc/                    freestanding C/POSIX-facing headers
  kernel/                  kernel subsystem interfaces
  efi/                     UEFI protocol definitions
libc/                    kernel-side freestanding library
kernel/
  arch/arm{,64}/           entry, MMU, vectors, timer, context switch, linker
  drivers/                 device model, UARTs, GIC, RTC, display, firmware
  exec/                    ELF loader
  fs/                      VFS, tmpfs, kifs, initramfs, devtmpfs, pipes
  kernel/                  boot, logging, panic, command line
  mm/                      physical map, buddy, slab, vmalloc, address spaces
  task/                    scheduler, processes, signals, syscalls
  tty/                     terminal core and Linux-compatible tty nodes
  uefi/                    EFI loader/runtime path
user/
  kinit/                   minimal userspace init policy
  ktest/                   userspace regression suite
  sh/                      split shell implementation
  toolbox/                 multi-call utility binary
initramfs/               initramfs assembly and symlink farm
utils/                   test harness, symbol generator, gdb helpers
agents/                  these handoff notes
```

## Building

```sh
make -j$(nproc)
make ARCH=arm -j$(nproc)
```

Important outputs:

- `kernel.kern`: bootable image for the selected architecture;
- `kernel.kern.gz`: compressed image;
- `kernel.elf`: symbols for debugging;
- `initramfs.cpio`: writable userspace root archive;
- `device.dtb`: QEMU-generated tree matching the selected machine/SMP setup;
- `compile_commands.json`: generated compile database.

The build appends compiler invocations to `commands.lst` and regenerates
`kernel.sym.cmd`. Do not include routine churn from either file in source
commits; restore them to `HEAD` after verification unless metadata itself is
the requested change.

Do not infer success by grepping localized make output. Check the command exit
status and read the tail. Deleted headers can leave stale `.d` files; if make
names a deleted prerequisite, remove only the affected subtree's `.d`/`.o`
artifacts and rebuild.

## Running

### Standard QEMU target

```sh
make qemu
```

The target generates `device.dtb`, boots the kernel/initramfs, uses serial
stdio, and opens a gdb server on port 1234. QEMU defaults are configurable:

```sh
make qemu QEMU_SMP=4 QEMU_MEMORY=512M
make qemu QEMU_ACCEL=tcg QEMU_CPU=cortex-a710
make ARCH=arm qemu
```

On an AArch64 host with readable/writable `/dev/kvm` and a QEMU binary that
provides the KVM accelerator, `QEMU_ACCEL` defaults to `kvm` and `QEMU_CPU` to
`host`; otherwise it defaults to TCG and `cortex-a710`. The same detection and
the same `QEMU`, `QEMU_MACHINE`, `QEMU_ACCEL`, and `QEMU_CPU` environment
overrides are used by `utils/run-tests.sh`.

### Device tree

`device.dtb` is generated from QEMU rather than maintained by hand:

```sh
make device.dtb QEMU_SMP=4
```

The rule asks QEMU for its `virt` DTB and round-trips it through `dtc` to remove
padding. Use a tree generated for the same CPU count as the boot. QEMU also
patches initrd addresses into the tree passed to a direct boot.

### UEFI boot

An ARM64 `kernel.kern` enters through `efi_post_entry` when copied to
`EFI/BOOT/BOOTAA64.EFI`. The test harness creates an ESP containing:

```
EFI/BOOT/BOOTAA64.EFI
initramfs.cpio
dtb.dtb
cmdline.txt
```

EDK2/AAVMF on QEMU `virt` supplies ACPI but no FDT, so `dtb.dtb` is important.
The loader search order is documented in `02-architecture.md`.

The ARM32 build also carries a PE32 EFI entry and can be installed as
`EFI/BOOT/BOOTARM.EFI`. That path builds, but has not yet been exercised under
32-bit UEFI firmware; the automated UEFI case is ARM64 only.

## Kernel command line

| Option | Effect |
|---|---|
| `loglevel=6` | INFO and more important; routine lifecycle noise stays hidden |
| `loglevel=7` | DEBUG |
| `loglevel=8` | VERBOSE, including routine task/ELF/syscall lifecycle logs |
| `mm_selftest` | memory-management self-tests |
| `fs_selftest` | filesystem/device self-tests |
| `sched_selftest` | scheduler tests |
| `memtest=<size>` | memory-pattern test over real allocator memory |
| `kernel_only_test` | power off after selected kernel suites without running userspace ktest |
| `poweroff_after_test` | start `/init --test`, then power off after completion |
| `dtb=<path>` | UEFI loader: explicit DTB path on the boot volume |

## Init and console flow

The first schedulable kernel task, `kernel_main`, must receive PID 1. It starts
the userspace `/init` child and waits for it. Normal init repeatedly runs
`/sbin/getty 115200 console linux`; getty makes the terminal controlling stdio
and execs the login shell. An unexpected init exit causes a kernel panic.

Tests deliberately use `/init --test`, which runs `/bin/ktest` instead of
getty. This keeps init policy separate from the regression suite and gives the
harness a deterministic exit status.

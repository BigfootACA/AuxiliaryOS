# Agent handoff notes

Working notes for anyone, human or agent, picking this kernel up.

**Read [`07-current-state.md`](07-current-state.md) first.** It records the
latest ARM64 and ARM32 builds, runtime results, generated-file policy, and the
remaining known failures.

The driver, SPI, USB, input, SCSI, AHCI, VirtIO auxiliary, EEPROM, flash and
ARM32 work is committed in focused local commits. The latest source state is
green for the focused ARM64 and ARM32 checks described there; the complete
SMP/bare/debug/memtest/UEFI matrix has not been rerun at the latest source tip.

## Index

| File | What is in it |
|---|---|
| [`01-project-overview.md`](01-project-overview.md) | What this is, how to build it, and how to run it |
| [`02-architecture.md`](02-architecture.md) | Boot, task, filesystem, device, time, and userspace architecture |
| [`03-conventions.md`](03-conventions.md) | House rules and recurring traps |
| [`04-testing.md`](04-testing.md) | Test suites, current counts, and the QEMU matrix |
| [`05-work-log.md`](05-work-log.md) | Important commits and why they exist |
| [`06-bugs-found.md`](06-bugs-found.md) | Defects found and the evidence behind them |
| [`07-current-state.md`](07-current-state.md) | **Exact state, what is broken, and the resume checklist** |
| [`08-open-issues.md`](08-open-issues.md) | Known limitations and deferred work |
| [`09-driver-subsystems.md`](09-driver-subsystems.md) | Driver work, subsystem by subsystem |

## Current snapshot

AuxiliaryOS is a freestanding ARM32/ARM64 kernel built with GNU C23 and tested on
QEMU `virt`. Committed: demand-paged userspace, SMP scheduling, Linux-style signals
and file syscalls, tmpfs/initramfs/devtmpfs, special files and symbolic links, a
driver-described TTY/console layer, a userspace init/getty flow, a POSIX-style
shell with interactive job control, and a BusyBox-style toolbox.

The first schedulable kernel task is named `kernel_main` and is required to be
PID 1. It creates `/init` as a userspace child, waits for it, and panics if it
exits during a normal boot. Automated boots pass `/init --test`, which runs
`/bin/ktest` and allows the kernel to power off afterward.

The device stack includes block, MTD, PCI/PCIe, GPIO, pinctrl, I2C, SPI,
regulator, VirtIO, USB, input, SCSI, AHCI and PMU support, plus AT24 and W25Q
drivers. See the subsystem and per-round reports for exact scope.

## Baselines

Latest focused verification on 2026-08-02:

- ARM64 full O0 build succeeds
- ARM64 memory suite: 257 passed, 0 failed
- ARM64 userspace `ktest`: 218 passed, 0 failed
- ARM32 full O0 build succeeds
- ARM32 memory suite: 257 passed, 0 failed, then reaches `kernel login:`
- QEMU CFI bank 0 at physical address zero and bank 1 both probe on ARM32/ARM64

The wider historical driver and harness results remain in `04-testing.md` and
the numbered reports. They should not be presented as a fresh full-matrix run.

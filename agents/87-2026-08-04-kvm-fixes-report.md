# KVM failure fixes report

Date: 2026-08-04

## Scope

This round fixed the two failures from the previous forced-KVM run:

- `all-smp1` hanging at the first ext2 mount.
- AAVMF reporting `Synchronous Exception at 0x484C` during the UEFI handoff.

Two read-only subagent reviews independently checked the scheduler/completion
locking and the UEFI/ARM64 handoff. The UEFI review also reproduced the early
handoff with KVM/GDB and confirmed the lost cached stack-frame return address.

## Scheduler and completion fix

The VirtIO block completion interrupt interrupted `schedule()` while that CPU
held `sched_lock`. The interrupt then entered `complete()`, tried to wake the
wait queue, and spun forever on the same lock.

- Added scheduler lock wrappers that save local IRQ state, mask IRQs before
  taking `sched_lock`, and restore the exact previous state after release.
- Converted scheduler, task, signal, syscall, and wait-queue users to the new
  wrappers.
- Made completion condition locks IRQ-safe.
- Added an IRQ-save guarded wait helper so a completion can release both its
  condition lock and IRQ mask before scheduling, then reacquire them in the
  correct order.

Local commit: `b37c9ee sched: mask interrupts around scheduler locks`.

## UEFI and ARM64 handoff fix

The loader had several invalid handoff assumptions:

- The memory-map key was captured before later allocations and PCI shutdown.
- The UEFI console backend could be flushed after boot services became invalid.
- Cached PE relocation writes were invalidated without first reaching PoC.
- `setup_cpu` originally cleared SCTLR through a zero mask, destroying required
  state; preserving all firmware state instead would retain policies such as
  WXN, so the final code establishes Linux-compatible MMU-off values.

The apparent AAVMF fault at `0x484C` was a secondary failure. KVM/GDB showed
that `setup_cpu` pushed its return address while the firmware D-cache was on,
then disabled the cache and popped the frame from PoC without cleaning it. The
stale return address sent execution to address zero, re-entering the AAVMF
reset vector; its subsequent firmware-volume scan faulted at `0x484C`.

- Allocate a firmware-owned memory-map buffer with 32 descriptor slots of
  slack, matching the Linux EFI stub policy.
- Refresh the map and key immediately before `ExitBootServices`, update the
  FDT from that final map, and retry once on `EFI_INVALID_PARAMETER`.
- Stop PCI and flush/unregister the UEFI console before the final map capture.
- Check and propagate `ExitBootServices` failure.
- Complete C-state reset before cleaning and invalidating the loaded image.
- Clean the initial setup-stack marker and both ends of `setup_cpu`'s saved
  frame before disabling the D-cache.
- Initialize SCTLR_EL1/EL2/EL3 to known little-endian MMU-off states instead of
  inheriting arbitrary firmware policy bits.

Local commit: `d6dcda8 uefi: harden the firmware handoff`.

## Verification

All builds were performed in the repository; no separate build tree was used.

Focused ext KVM gate with the current image:

```text
ext2/ext3/ext4 integration: 75 passed, 0 failed
```

The ext2, ext3, and ext4 images all passed host `e2fsck` verification after the
guest writes. The focused log contained no panic, unhandled exception, recursive
exception, or failed assertion.

Focused AAVMF/KVM gate with fresh variables:

- UEFI runtime services were mapped.
- All 13 kernel/driver suites reported zero failures.
- The guest reached `Powering off` with no synchronous exception.

The complete suite was then run exactly once with forced KVM:

```sh
env QEMU_ACCEL=kvm QEMU_CPU=host utils/run-tests.sh -k -j4
```

Result:

```text
PASS: 84 checks, 0 failures
```

Notable coverage included the 4-CPU suite, the full `ktest` result of 587/0,
bare-root boots, both memtest modes at 37/0 with zero bad words, post-write ext
filesystem checks, and the complete UEFI fast path. Logs are retained at
`/tmp/kernel-tests.wZH8df`.

`git diff --check` passed. `commands.lst` and `kernel.sym.cmd` are ignored,
untracked build outputs; `git log --all -- commands.lst kernel.sym.cmd` is empty,
so neither file exists in repository history. No remote push was performed.

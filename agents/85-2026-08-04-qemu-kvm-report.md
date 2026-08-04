# QEMU KVM startup report

Date: 2026-08-04

## Outcome

QEMU launch paths now use KVM automatically when the execution environment
supports it. The common detector requires all of the following:

- an AArch64 host;
- readable and writable access to `/dev/kvm`;
- a selected QEMU binary whose accelerator list contains `kvm`.

When those conditions hold, ARM64 boots use `-accel kvm -cpu host`. Otherwise
they use `-accel tcg -cpu cortex-a710`. ARM32 remains on TCG with
`cortex-a7`, because this project does not yet have a verified ARM32 KVM
configuration.

## Integration

- `make qemu` and `make device.dtb` share the detector and therefore generate
  and boot with matching accelerator, CPU, machine, SMP, and memory settings.
- `utils/run-tests.sh` now uses the same automatic selection for direct boots,
  DTB generation, and UEFI boots.
- `QEMU`, `QEMU_MACHINE`, `QEMU_ACCEL`, and `QEMU_CPU` remain explicit
  overrides. An explicit KVM accelerator selects the `host` CPU unless the
  CPU is also overridden.
- The test harness reports its selected accelerator and CPU in non-quiet mode.

## Validation

- `sh -n utils/qemu-accel.sh`: passed.
- `bash -n utils/run-tests.sh`: passed.
- Native detection on this AArch64 host without `/dev/kvm`: selected `tcg`.
- Simulated accessible KVM device with the host QEMU KVM backend: selected
  `kvm`.
- Simulated wrong host architecture: selected `tcg`.
- Simulated QEMU without a KVM backend: selected `tcg`.
- ARM64 Makefile dry-runs covered automatic TCG, explicit KVM/host, and
  explicit accelerator/CPU overrides.
- ARM32 Makefile dry-run retained TCG and `cortex-a7`.
- In-tree incremental build: passed.
- DTB generation through the automatic TCG fallback: passed.
- Short ARM64 TCG boot reached `kernel-only tests finished` and clean PSCI
  poweroff.
- `git diff --check`: passed.

This host has no `/dev/kvm`, so an actual KVM-backed guest could not be run.
The KVM selection path was validated with the real QEMU accelerator list and
a simulated accessible device node. The multi-minute full regression suite
was not repeated because runtime kernel and userspace code did not change.

No remote push was performed.

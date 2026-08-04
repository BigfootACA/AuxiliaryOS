# Testing

The latest source tip has fresh focused ARM64 and ARM32 coverage, but not a
fresh run of the complete ARM64 matrix. Keep that distinction when reporting
results; a successful single-CPU boot does not imply SMP, bare-root, debug,
memtest or UEFI coverage.

## Full ARM64 harness

```sh
utils/run-tests.sh          # full output
utils/run-tests.sh -q       # summary only
utils/run-tests.sh -k       # retain /tmp/kernel-tests.XXXXXX
utils/run-tests.sh -q -k    # normal final verification
```

The harness requires `qemu-system-aarch64`, `aarch64-linux-gnu-gcc`, `dtc` and
`cpio`. It performs an ARM64 build, creates matching DTBs and boots every case.
Direct boots have a 90-second timeout; UEFI has 300 seconds. Every boot must
exit successfully and log `Powering off`.

On an AArch64 host, the harness uses KVM automatically when `/dev/kvm` is
readable and writable and the selected QEMU binary lists a KVM accelerator.
Otherwise it uses TCG. `QEMU`, `QEMU_MACHINE`, `QEMU_ACCEL`, and `QEMU_CPU`
can be set in the environment to override the automatic configuration.

The last complete 88-check run was during the extended driver round, before
the later ARM32, errno, signal and physical-zero mapping changes. It reported
86 passes and two SMP-4 shutdown failures. Both affected guests completed all
tests and began poweroff before taking the recorded recursive exception. This
is historical evidence, not a current full-matrix result.

## Latest focused results

Fresh results from 2026-08-02 at the current source state:

| Architecture | Check | Result |
|---|---|---|
| ARM64 | in-tree O0 `make -j4 all` | passed |
| ARM64 | memory management | 257 passed, 0 failed |
| ARM64 | userspace `ktest` | 218 passed, 0 failed |
| ARM64 | CFI probe | bank 0 at physical zero and bank 1 detected |
| ARM64 | shutdown | normal PSCI poweroff |
| ARM32 | clean in-tree O0 `make ARCH=arm -j4 all` | passed |
| ARM32 | memory management | 257 passed, 0 failed |
| ARM32 | CFI probe | bank 0 at physical zero and bank 1 detected |
| ARM32 | boot | reached `kernel login:` |

Filesystem (173/0), scheduler (55/0), kernel memtest (37/0 with zero bad
words), and the driver suites have passing historical matrix results, but they
were not all rerun at the latest source tip. ARM32 full userspace testing is
also not green: a previous wider run reproduced the existing `getdents64` and
extended-toolbox failures, then timed out later in the signal/sleep sequence.

## Boot matrix

`utils/run-tests.sh` currently runs:

- all kernel and userspace suites with initramfs at SMP 1, 2 and 4;
- the same suites from the built-in root at SMP 1 and 4;
- a plain INFO boot;
- DEBUG boots with and without initramfs;
- a four-CPU VERBOSE lifecycle boot;
- normal and DEBUG memtest boots;
- one ARM64 UEFI/AAVMF boot when firmware is installed.

QEMU's DT depends on `-smp`, and direct boot patches initrd locations into the
tree. Generate a matching tree for interactive work:

```sh
make device.dtb QEMU_SMP=4
```

The harness creates its own per-SMP trees and round-trips them through `dtc` to
remove QEMU padding. Its UEFI case creates a private ESP and writable copy of
`AAVMF_VARS.fd`; missing firmware causes an explicit skip.

## Failure criteria

A case fails on any of these:

- nonzero or timed-out QEMU exit;
- no `Powering off` completion marker;
- `PANIC`, `Unhandled CPU Exception` or `recursive exception`;
- a self-test summary with a nonzero failed count;
- a line beginning `FAIL:`;
- a memtest summary with failures or bad words;
- no serial output.

Additional assertions verify boot path, root filesystem, PID 1/init, logging
level, TTY behavior, firmware behavior and subsystem-specific completion text.

## Driver self-tests

`driver_selftest` runs after devices probe and the scheduler starts. Providers
run before consumers. The integration script currently checks these results:

| Suite | Expected result |
|---|---|
| clock | all checks passed |
| regulator | 13 passed, 0 failed |
| GPIO/pinctrl | 13 passed, 0 failed |
| I2C | self-test passed |
| AT24 | 14 passed, 0 failed |
| SPI | 33 passed, 0 failed |
| W25Q | 22 passed, 0 failed |
| input | 19 passed, 0 failed |
| USB | 26 passed, 0 failed |
| SCSI | 12 passed, 0 failed |
| AHCI | 9 passed, 0 failed |
| MTD | self-test passed |
| block | 6 passed, 0 failed |
| VirtIO core | all checks passed |
| VirtIO I2C/SPI/GPIO | 26 passed, 0 failed |
| PCI | all checks passed |
| PMU | self-test passed |

Most of the SPI, USB, SCSI/AHCI, VirtIO auxiliary, AT24 and W25Q coverage uses
synthetic backends. It validates core state machines and cleanup, not physical
controller timing or real-device electrical behavior.

## Testing real VirtIO

QEMU's MMIO VirtIO transport defaults to legacy version 1, while this kernel is
modern-only. A real device test therefore needs:

```sh
-global virtio-mmio.force-legacy=false
```

Dump the DTB with the same `-device` options used for the boot. For block, also
check the reported capacity; `16384 sectors` against an 8 MiB image proves the
driver read device configuration rather than printing a default.

## Regression traps

- Each exec argument/environment string is copied through a 4096-byte buffer;
  split large `sh -c` test programs.
- Do not assert fixed scheduling iteration counts across CPU counts. Wait for
  the state transition.
- Sample allocator/log counters before calling `check()`, because reporting
  allocates.
- Switching `ARCH` in one output tree can leave incompatible common objects.
  Use the project's `make clean` before a cross-architecture in-tree rebuild.
- Build updates `commands.lst` and `kernel.sym.cmd`; restore routine churn
  before staging source.

## Final verification sequence

1. `git diff --check`
2. `make -j4 all`
3. Run the focused QEMU case needed for the change
4. `utils/run-tests.sh -q -k` for a release-level ARM64 check
5. Clean, rebuild and boot `ARCH=arm` when shared code changed
6. Restore generated metadata, inspect `git status --short`, then stage exact
   paths

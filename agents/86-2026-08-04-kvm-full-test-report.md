# Full KVM regression report

Date: 2026-08-04

## Environment

- Host: AArch64 Linux 6.18.5.
- QEMU: `qemu-system-aarch64` 10.2.0.
- `/dev/kvm`: character device 10:232, readable and writable by the test user.
- Preflight `make device.dtb QEMU_ACCEL=kvm QEMU_CPU=host`: passed.

The complete suite was run with no automatic fallback:

```sh
env QEMU_ACCEL=kvm QEMU_CPU=host utils/run-tests.sh -k -j4
```

The harness confirmed `accel=kvm cpu=host`. Logs were retained at
`/tmp/kernel-tests.eOdgEp`.

## Result

The suite exited with status 1 and reported 84 checks with 26 failures. There
were two root case failures; the other 24 failures were behaviour assertions
against logs truncated by those failed cases.

### Direct full userspace case

`all-smp1` timed out at its 360-second limit. Before the stall, all selected
kernel suites passed, including memory management 258/0, filesystem 187/0,
and scheduler 55/0. Userspace ktest then reached the first ext integration
partition and stopped after entering the mount syscall for `/dev/vda1`:

```text
[    6.035670] ... pass: create an ext mount point
[    6.038256] ... syscall: mount(...)
```

There was no panic, exception, failed-suite summary, successful mount return,
or poweroff after that line. This caused all later userspace behaviour probes
to fail because the harness copies `all-smp1.log` to its plain/debug/verbose
reference logs.

### UEFI case

The KVM UEFI case loaded the image, command line, DTB, and initramfs, then
failed immediately after `prepare platform for jump to kernel`:

```text
UEFI firmware (version  built at 23:16:31 on Aug 28 2025)
Synchronous Exception at 0x484C
```

QEMU consequently reached the 300-second UEFI timeout. The UEFI loader
presence checks passed, while runtime-services mapping and fast-path poweroff
checks failed.

## Passing coverage

- In-tree build, CPIO readability, and static kinit checks passed.
- Four-CPU initramfs kernel suite passed and powered off normally.
- One- and four-CPU bare-root kernel suites passed and powered off normally.
- Default and debug memtests each passed 37/0 with zero bad words.
- Host verification reported all ext2/ext3/ext4 images consistent after the
  guest run.
- The short direct KVM boots exercised SMP, memory management, filesystem,
  scheduler, driver, and poweroff paths successfully.

This round only ran and analyzed the requested full KVM test. No source fix or
timeout change was made, and no remote push was performed.

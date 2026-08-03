# VirtIO PCI probe warning fix report

Date: 2026-08-03

## Symptom

QEMU exposed two default transitional VirtIO PCI functions:

```text
0000:00:01.0 [1af4:1000] network controller
0000:00:02.0 [1af4:1005] entropy controller
```

Both matched the broad Red Hat/Qumranet PCI ID table, but the transport probe
accepted only modern-only IDs `0x1040` through `0x107f`. The PCI core therefore
reported two misleading warnings:

```text
probe by virtio-pci failed: No such device
```

## Fix

- Followed Linux `drivers/virtio/virtio_pci_modern_dev.c` device-type mapping:
  - transitional identities `0x1000` through `0x103f` take their VirtIO device
    type from the PCI subsystem device ID;
  - modern-only identities `0x1040` through `0x107f` subtract `0x1040`.
- Retained the modern VirtIO 1.x capability transport. This change does not add
  the legacy BAR transport.
- Kept capability validation strict. Malformed modern capabilities remain real
  probe errors.
- Made a driver's `ENODEV` probe result a normal PCI decline at DEBUG level;
  all other probe failures still produce WARN with the returned error value.
- Avoided warning from the VirtIO transport when a legacy-only device simply
  has no modern common/notify/ISR capability set.
- Updated the open-issues description from unsupported transitional devices to
  unsupported legacy-only devices.

## Regression coverage

- Added VirtIO PCI type-mapping checks for both transitional range endpoints,
  a modern block identity, a zero subsystem type, and IDs below and above the
  accepted ranges.
- Reproduced the original pair with `virtio-net-pci` and `virtio-rng-pci` before
  the fix: two matching WARN records.
- Repeated the same boot after the fix:
  - both PCI functions bound to `virtio-pci`;
  - matching WARN count was zero.
- Repeated the boot with `disable-modern=on` on both devices:
  - both legacy-only devices were declined at DEBUG level;
  - VirtIO PCI WARN count was zero.

## Verification

- In-tree optimized ARM64 build passed with:

  ```sh
  make -j4 OPTIMIZE=2 LTO=0 all
  ```

- The final full ARM64 QEMU TCG boot used Cortex-A710, one CPU, both
  transitional PCI devices, all kernel suites, the complete userspace
  regression, and a 512 KiB memory pattern test.
- Final results:
  - both `0000:00:01.0` and `0000:00:02.0` bound to `virtio-pci`;
  - original VirtIO PCI probe WARN count: zero;
  - VirtIO PCI mapping self-test: all checks passed;
  - memory management: 257 passed, 0 failed;
  - filesystem: 175 passed, 0 failed;
  - scheduler: 55 passed, 0 failed;
  - userspace `ktest`: 448 passed, 0 failed;
  - kernel memory patterns: 37 passed, 0 failed, 0 bad words;
  - every driver suite reported zero failures;
  - normal poweroff after 160.58 seconds.
- Full log: `/tmp/virtio-pci-full.log`.
- Elapsed-time record: `/tmp/virtio-pci-full.time`.
- `git diff --check` passed.
- `commands.lst` and `kernel.sym.cmd` remain ignored and absent from Git
  history.
- No changes were pushed.

## Local commits

- `64f19c3` `pci: treat ENODEV probe rejection as normal`
- `f667627` `virtio: support transitional PCI identities`


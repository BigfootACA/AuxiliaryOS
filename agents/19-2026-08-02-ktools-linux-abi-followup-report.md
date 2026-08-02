# Ktools Linux ABI Follow-up Report

Date: 2026-08-02

## Scope

This round audited the shared `ktools` implementation against Linux mainline
UAPI definitions in `/mnt/linux-mainline` and the host usbutils, pciutils,
i2c-tools, and mtd-utils command-line behavior. The applet registration and
initramfs links were also cross-checked.

The same 30 applet names are present in `user/ktools/main.c`,
`initramfs/Makefile`, and `kernel/fs/kifs/kifs.c`.

## ABI Results

- The I2C userspace structures, flags, and ioctl numbers match Linux on ARM32
  and ARM64.
- The PCI procfs ioctls and public PCI register constants match Linux on ARM32
  and ARM64.
- The USB descriptor structures and `usbdevfs` ioctl encodings match Linux on
  ARM32 and ARM64.
- The MTD structures and ioctl encodings used by these applets match Linux on
  ARM32 and ARM64.
- The USB core now retains all configuration descriptors and can select a
  non-primary configuration by `bConfigurationValue`. This resolved the
  secondary-configuration issue found during the initial audit.
- The former aggregate 64 KiB userspace USB descriptor limit has also been
  removed by concurrent USB work.

## Changes

- `setpci` now opens PCI configuration nodes read-only for pure register reads.
  It requests write access only for groups containing an `=` operation, and
  `-D` dry-run mode always remains read-only. This matches pciutils behavior
  and allows unprivileged reads on Linux-compatible procfs permissions.
- `usbhid-dump` now treats zero address and model components as wildcards, as
  documented by the upstream command. Examples include `-s 0`, `-s 1:0`,
  `-s 0:2`, `-d 0000`, `-d 1234:0000`, and `-d 0000:5678`.
- The `usbhid-dump` help text now documents the zero-component wildcard rule.

Files changed by this audit:

- `agents/19-2026-08-02-ktools-linux-abi-followup-report.md`
- `user/ktools/setpci.c`
- `user/ktools/usbhid-dump.c`

## Verification

Strict repository-equivalent `-fsyntax-only` compilation passed without
warnings for `setpci.c` and `usbhid-dump.c` on both ARM32 and ARM64, using
`arm-none-eabi-gcc` and `aarch64-linux-gnu-gcc` respectively.

Whitespace checks passed for both untracked source files. The final report is
checked separately after creation.

No object-producing build was run in this audit because multiple agents were
editing the shared build tree concurrently. The parent agent owns the final
centralized ARM32/ARM64 builds, runtime tests, clean-worktree checks, and
functional commits.

## Remaining Functional Gaps

- `mtd:<name>` syntax is advertised by `flash_erase`, `flashcp`, `mtdinfo`, and
  `mtdpart`, but `ktool_mtd_open()` currently returns `EOPNOTSUPP` for every
  named device. The kernel has internal MTD names but does not yet expose the
  `/proc/mtd` or sysfs discovery interface needed to resolve them.
- VirtIO I2C reports fewer SMBus emulation capabilities than Linux mainline.
  SMBus block transactions and PEC are not implemented, while Linux
  virtio-i2c advertises `I2C_FUNC_I2C | I2C_FUNC_SMBUS_EMUL`.
- `ktool_i2c_open()` accepts numeric bus identifiers and paths but does not
  resolve adapter names. `i2cdetect -l` probes only numeric adapters 0 through
  255 instead of enumerating an unbounded Linux-style device namespace.

These are feature-coverage differences rather than structure-layout or ioctl
number mismatches. They should be addressed in separate functional commits.

No commit was created by this subagent; the parent agent owns integration and
commit splitting.

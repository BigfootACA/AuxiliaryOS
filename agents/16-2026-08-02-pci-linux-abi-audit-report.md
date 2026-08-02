# PCI Linux ABI Audit Report

Date: 2026-08-02

## Scope

This round audited the PCI procfs interface and the `lspci`, `setpci`, and
`pcilmr` applets against Linux mainline and the host pciutils commands. No USB,
GPIO, I2C, MTD, integration-list, or generated-command file was modified by
this audit.

Primary Linux references were:

- `drivers/pci/proc.c` for configuration reads, writes, seeks, ioctls,
  `/proc/bus/pci/devices`, and proc directory names.
- `drivers/pci/probe.c` for 256-byte and 4096-byte configuration-space sizing.
- `include/uapi/linux/pci.h` and `include/uapi/linux/pci_regs.h` for ioctl and
  register constants.
- `arch/arm/include/asm/pci.h`, `arch/arm64/include/asm/pci.h`, and
  `include/asm-generic/pci.h` for architecture-specific proc directory names.
- `include/linux/dirent.h` and `fs/readdir.c` for the `getdents64` record layout
  and eight-byte record alignment.

## Changes

- Added Linux's `PCI_CFG_SPACE_SIZE` and `PCI_CFG_SPACE_EXP_SIZE` constants.
- Added `pci_dev.cfg_size`; enumeration now assigns 256 bytes to conventional
  PCI functions and 4096 bytes to PCIe functions.
- Made proc configuration read, write, stat size, and seek limits use the
  device configuration size. Seeking beyond the fixed size now returns
  `EINVAL`, and accesses at the end return Linux-style EOF or short counts.
- Made `/proc/bus/pci` use Linux architecture naming: ARM32 omits domain zero
  but includes nonzero domains, while ARM64 always includes the domain.
  Noncanonical alias directory names are rejected.
- Hardened PCI `getdents64` consumers with a compile-time offset assertion,
  aligned buffers, record-bound checks, eight-byte alignment checks, and a
  bounded NUL search before parsing names.
- Recorded each proc node's actual configuration size in the userspace scan.
  `lspci -xxxx` clamps dumps to that size, and `setpci` rejects operations that
  cross it.
- Made normal and machine-readable `lspci` output suppress domain numbers only
  when the machine contains domain zero exclusively; `-D` still forces them.
- Expanded PCI selftests for unaligned decomposition, 256-byte and 4096-byte
  read/write boundaries, fixed-size seek, `PCIIOC_CONTROLLER`, configuration
  node size, and the architecture-specific proc directory name.

Files changed by this audit:

- `agents/16-2026-08-02-pci-linux-abi-audit-report.md`
- `include/kernel/pci.h`
- `include/stdc/linux/pci_regs.h`
- `kernel/drivers/pci/probe.c`
- `kernel/drivers/pci/procfs.c`
- `kernel/drivers/pci/selftest.c`
- `user/ktools/pci-common.c`
- `user/ktools/pci-common.h`
- `user/ktools/lspci.c`
- `user/ktools/setpci.c`

## Verification

Strict `-fsyntax-only` compilation with the repository's full warning and
freestanding flags passed for every `kernel/drivers/pci/*.c` file on ARM32 and
ARM64. The same checks passed for `pci-common.c`, `lspci.c`, `setpci.c`, and
`pcilmr.c` with `-DUSER` on both architectures.

`git diff --check` passed for tracked PCI changes. `git diff --no-index
--check` produced no whitespace diagnostics for each untracked PCI source and
header.

The focused runtime checks are present in `pci_selftest()`, but this subtask did
not perform an object-producing full build or QEMU boot because other agents
were concurrently editing the shared in-tree build. This avoided overwriting
their objects, `commands.lst`, or `kernel.sym.cmd`.

## Intentional Limitations

- PCI proc mmap is not implemented. `PCIIOC_MMAP_IS_IO`,
  `PCIIOC_MMAP_IS_MEM`, and `PCIIOC_WRITE_COMBINE` therefore return `EINVAL`;
  `PCIIOC_CONTROLLER` is implemented with the Linux value and behavior.
- This kernel has no Linux-equivalent capability and lockdown model. Proc
  configuration access is controlled by open mode, without Linux's
  `CAP_SYS_ADMIN`, `CAP_SYS_RAWIO`, or lockdown checks.
- The current PCI core represents conventional PCI and PCIe. PCI-X Mode 2
  extended configuration sizing is not detected.
- `pcilmr` supports discovery and capability reporting only; active electrical
  lane margining is explicitly rejected.
- `setpci` currently has one effective selector group rather than pciutils'
  repeated selector/operation group grammar.

No commit was created by this audit; the parent agent owns integration,
runtime testing, clean-worktree checks, and functional commit splitting.

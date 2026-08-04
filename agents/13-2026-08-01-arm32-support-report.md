# ARM32 support completion report

Date: 2026-08-01

## Outcome

ARM32 now completes both O0 and O2 builds and boots on QEMU `virt` through
device initialization, root filesystem setup, PID 1 and the interactive login
prompt. The QEMU make target is self-contained: it generates an ARM32 DTB in
the output directory and uses the matching kernel and initramfs from that
directory.

Source and regression-test changes were kept in functional local commits.
Nothing was pushed and Git history was not rewritten in this round.

## Final commits

- `faba795 driver: keep device layout stable on ILP32`
- `c12a9aa user: zero kernel identity probe arguments`
- `771bf18 test: preserve environment during identity probe`
- `b84abfe arm: make QEMU boot self-contained`
- `b934211 toolbox: initialize ls allocation state`
- `5c31241 pci: initialize ECAM access address`
- `1d2a1de test: validate W25Q program offsets`
- `65ed733 arm: disable broken LTO optimization path`
- `f70a285 arm64: avoid conflicting TLB declarations`
- `a33628b arm64: order full TLB invalidation`
- `ef23628 arm64: broadcast full TLB invalidation`
- `cf4e957 arm64: broadcast inline TLB invalidation`

Earlier ARM32 architecture, ELF32, syscall, signal and userspace changes remain
split across their existing focused commits below these final fixes.

## Device layout fix

The first runtime failure came from an ILP32 layout mismatch in `struct device`.
The creating translation unit stored `device.data` at offset `0x88`, while the
PL011 driver read offset `0x90` and interpreted an early-heap marker as a
pointer. Giving the driver-private union an explicit 64-bit alignment keeps the
layout stable across ARM32 translation units.

## Identity syscall fix

The O0 userspace image initially reached PID 1 but failed to execute
`/sbin/getty` with `EFAULT`. A subagent reproduced the failure with an O2 kernel
and O0 initramfs and traced the syscall arguments in QEMU:

- the old `is_linux()` called the variadic syscall wrapper with no explicit
  arguments;
- the ARM32 assembly wrapper always loaded six arguments;
- stale O0 stack values passed the initial environment-vector address as the
  identity buffer length;
- the kernel identity string overwrote `envp[0]`, so the later `execve` failed
  while copying the environment.

The fix passes six zero arguments explicitly. The accompanying userspace test
asserts that the identity probe preserves the initial environment.

## QEMU build integration

ARM32 now defines parameterized QEMU defaults for machine, CPU, acceleration,
SMP count and memory. The Linux link rules now:

- generate `$(O)/device.dtb` by asking QEMU for the selected machine DTB;
- compact the raw padded tree with `dtc`;
- depend on `$(O)/kernel.kern`, `$(O)/initramfs.cpio` and the generated DTB;
- pass all three output-directory artifacts to QEMU with `loglevel=7`.

The defaults are `virt,virtualization=off`, `cortex-a7`, TCG, one CPU and
128 MiB. They can be overridden through the corresponding `QEMU_*` variables.

## Optimized build

ARM32 keeps `-O2` but appends `-fno-lto` to C and C++ compilation. GCC/BFD LTO
was dropping ARM EABI helper definitions while linking the project's thin
archives; regular optimized objects retain the helpers and still produce
optimized machine code. The O2 audit also exposed three real uninitialized
paths, fixed separately in toolbox `ls`, PCI ECAM access and the W25Q selftest.

## ARM64 regression checks

The final cross-architecture build found an ARM64 header conflict between an
external `arm_inv_tlb_el1` declaration and the same name generated as a static
inline by `reference/sctlr.h`. The external declaration now lives only in its
actual VMA caller. A subagent then audited the external and inline TLB helpers:
both now use the required sequence
`dsb ishst; tlbi vmalle1is; dsb ish; isb`, including inner-shareable broadcast
for shared page-table updates.

These changes were split into four commits. A clean ARM64 O0 build completed,
the affected ARM64 O2 objects compiled, and a two-CPU QEMU boot started CPU 1
and reached `kernel login:`. A full ARM64 O2 link still has a pre-existing
failure on the unavailable `__udivti3` compiler helper in timer/RTC code; none
of those files or the common optimization flags changed in this ARM32 round.

## Verification

A fresh output directory was used:

```sh
make ARCH=arm O=/tmp/test1-arm-qemu-rules.hOX8Cl -j4 all
timeout 30s make ARCH=arm O=/tmp/test1-arm-qemu-rules.hOX8Cl qemu
```

The build completed successfully and produced:

- a 7,498-byte ARM32 DTB after `dtc` compaction;
- an ARM bootable kernel image;
- an ASCII newc initramfs archive.

The QEMU target regenerated the DTB, initialized the ARMv7 MMU, GICv2, timer,
devices, tmpfs/initramfs, devtmpfs and scheduler, then printed:

```text
AuxiliaryOS 771bf18 (kernel)
kernel login:
```

The identity regression also passed under `poweroff_after_test`:

```text
the identity probe preserves the initial environment
```

After the ARM64 follow-up commits, a subagent repeated the ARM32 verification
against final `HEAD` `cf4e957` without overriding `TMPDIR`. Both the complete
O0 and `OPTIMIZE=2` builds passed, and the O0 image again reached
`kernel login:` in QEMU. The subagent made no source or index changes.

## Repository state

Each small fix was staged by explicit path and committed separately. After the
final `cf4e957` commit, the index was empty and every path changed for ARM32 or
the ARM64 regression checks matched `HEAD`. The global worktree still contains
pre-existing unrelated user changes and the deliberately untracked `agents/`
reports.

No history rewrite occurred. The pre-existing safety stash named
`backup/pre-arm32-worktree-20260801` remains available. No push was performed.

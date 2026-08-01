# Current state - READ THIS FIRST

## Status

The requested driver, SPI and ARM32 work is committed locally. The latest
follow-up fixes also build and pass focused runtime checks on both ARM64 and
ARM32. Nothing has been pushed, and no history rewrite was performed in the
2026-08-02 follow-up round.

The latest source commits are:

```text
3506332 arm64: avoid errno macro in hypervisor response
2d07281 libc: route errno through an accessor
bc0420d signal: preserve pending signals across exec
cdef46f mm: map physical zero through a vmalloc alias
945262d arm64: free detached page-table subtrees
f112011 mm: restrict physical aliases to address zero
```

The first four close pre-existing ARM32-adjacent worktree changes. `945262d`
fixes an ARM64 allocation-failure leak found during subagent review. `f112011`
limits the new alias API to its actual purpose: mapping ranges that begin at
physical address zero without making virtual address zero usable.

## Fresh verification

All builds used the repository output tree. No separate `O=` directory or
custom `TMPDIR` was created.

### ARM64

- `make -j4 all`: passed.
- QEMU `virt`, TCG, Cortex-A710, one CPU: passed.
- Both CFI banks probed; bank 0 is at physical address zero.
- Memory suite: 257 passed, 0 failed.
- The physical-zero test verified translation to PA 0, duplicate reference
  sharing, conflicting-attribute rejection, final unmap, accounting recovery,
  overflow handling and preservation of the virtual null guard.
- Userspace `ktest`: 218 passed, 0 failed.
- Reached normal PSCI poweroff.

### ARM32

The first `make ARCH=arm -j4 all` was attempted immediately after an ARM64
build and failed because common userspace objects still contained AArch64 ELF.
After the project's in-tree `make ARCH=arm clean`, a fresh
`make ARCH=arm -j4 all` passed. This is a build-system cache limitation, not a
source failure.

- QEMU `virt`, TCG, Cortex-A7, one CPU: booted.
- Both CFI banks probed, including bank 0 at physical address zero.
- Memory suite: 257 passed, 0 failed.
- Reached `kernel login:`.
- The focused boot was intentionally stopped by its outer timeout after the
  login prompt.

The ARM32 boot also logs that PCI ECAM probing cannot represent QEMU's full
64-bit PCI window in the ILP32 resource model and returns `EOVERFLOW`. Other
devices continue probing. Treat ARM32 PCI as unsupported until the resource
model or window filtering is extended.

## Verification boundary

Do not report the latest source as fully matrix-green. The complete ARM64
SMP/bare/debug/memtest/UEFI harness was not rerun after the ARM32, errno,
signal and physical-zero changes. The most recent 88-check extended-driver run
predates them and had two SMP-4 shutdown failures after guest tests completed.

A previous wider ARM32 userspace run reproduced two known failures
(`getdents64` and the extended toolbox script), then stalled after the SIGSEGV
test in a later signal/sleep stage and hit the outer timeout. The focused errno
and pending-signal-exec probes passed, but the full ARM32 userspace suite still
needs diagnosis. ARM32 SMP, UEFI and current-tip O2 runtime coverage are also
missing.

## Generated files

`commands.lst` and `kernel.sym.cmd` are tracked generated metadata. Both were
changed by cross-architecture builds and restored to `HEAD` before staging.
`compile_commands.json`, images, DTBs and object files are build products and
are not part of the commits.

Switching architectures in the same output tree requires a clean rebuild:

```sh
make clean
make ARCH=arm -j4 all
```

Do not solve that by reusing stale common objects, and do not create a separate
output directory when the user has requested an in-tree retry.

## Known high-risk areas

- ARM64 `hyp.S` has no live caller or EL2 regression test. Review found several
  suspicious pre-existing paths: register mismatch in the EL check, a likely
  call-table scale mismatch, unreachable range-error code, an errno address
  that is never written, and a stack-slot clear that may target saved LR.
- Non-coherent DMA semantics, GPIO IRQ domains, generic device hotplug, block
  unregister and PMU secondary-CPU setup remain incomplete.
- The full ARM64 O2 link historically fails on the unavailable `__udivti3`
  helper in timer/RTC code.
- ARM32 PCI ECAM, full userspace, SMP and UEFI remain unverified or failing as
  described above.
- SPI, USB, SCSI/AHCI, VirtIO auxiliary, AT24 and W25Q mostly have synthetic
  rather than real-controller coverage.

See [`08-open-issues.md`](08-open-issues.md) for subsystem detail.

## Git state and safety

No push was performed. No history rewrite was needed in this round. Existing
backups remain available, including:

```text
stash@{0}: backup/pre-arm32-worktree-20260801
backup/pre-split-877456b
backup/pre-split-b3d3aa6
backup/pre-usb-split-57151b8
```

If history ever needs rewriting again, create and verify a new backup ref
first. Do not reuse these names as proof that a future rewrite is protected.

## Resume checklist

1. Start with `git status --short` and read the newest dated report.
2. Reproduce the ARM32 full-userspace timeout with a bounded serial log and
   isolate the post-SIGSEGV signal/sleep stage.
3. Decide whether ARM32 PCI should filter unusable 64-bit windows or grow a
   wider resource representation.
4. Add explicit EL2 tests before changing the suspicious ARM64 hypercall
   assembly.
5. Run `utils/run-tests.sh -q -k` to establish a fresh ARM64 matrix baseline,
   paying special attention to SMP-4 shutdown and UEFI.
6. Preserve focused commit boundaries and never push unless explicitly asked.

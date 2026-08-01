# Worktree organization and ARM32 follow-up report

Date: 2026-08-02

## Request

Inspect every uncommitted path, organize the work into small functional
commits, test source and tests, write a report under `agents/`, keep the
worktree clean after each completed group, and do not push. The user also
required the ARM32 retry to use the repository output tree rather than a
separate temporary `O=` or `TMPDIR`.

## Starting state

The source work from the previous round was already committed through
`cdef46f`; `git status --short` contained only the untracked `agents/`
directory. `commands.lst` and `kernel.sym.cmd` matched `HEAD`.

Subagent review of `cdef46f` found two follow-up issues before the worktree was
declared complete:

- ARM64 mapping failure freed only the root page of a newly allocated,
  unattached page-table subtree and could leak nested tables.
- The new `vmap_phys()` API was generic enough to create aliases with memory
  attributes that conflict with existing non-vmalloc mappings, even though its
  only intended use was a device range beginning at physical address zero.

## Source commits

The full organized source series for the pending work is:

```text
3506332 arm64: avoid errno macro in hypervisor response
2d07281 libc: route errno through an accessor
bc0420d signal: preserve pending signals across exec
cdef46f mm: map physical zero through a vmalloc alias
945262d arm64: free detached page-table subtrees
f112011 mm: restrict physical aliases to address zero
```

`945262d` is deliberately a one-line standalone correction rather than an
amendment to `cdef46f`. It calls `mmu_free_tbl_rec(next, level + 1)` when a new
ARM64 subtree fails before attachment.

`f112011` renames the public helper to `vmap_phys_zero()`, removes its physical
address argument and always maps from PA 0. The vmalloc metadata no longer
pretends to describe arbitrary physical areas. The updated self-test covers:

- unaligned length rejection and mapping-length overflow;
- translation of the alias to physical address zero;
- preservation of the virtual null-address guard;
- exact duplicate reference sharing;
- conflicting memory-attribute rejection;
- survival after one release and unmap after the final release;
- return of vmalloc accounting to its baseline.

No page-table allocation fault-injection framework exists, so the recursive
failure cleanup received build and code-review coverage rather than a forced
runtime allocation-failure test.

## Documentation commits

The previously untracked documentation was kept separate from source:

```text
311adff docs: add project handoff notes
fc959c5 docs: record completed development rounds
```

`311adff` contains the maintained `README` and files 01-09. It removes stale
claims that drivers were uncommitted or the tree could not boot, updates ARM32
architecture and signal descriptions, records current driver lifecycles and
limits, and distinguishes focused verification from the complete matrix.

`fc959c5` contains reports 10-13 as point-in-time history. Statements such as
"uncommitted at the time" were intentionally preserved inside those dated
reports rather than rewritten as if they described the current tree.

## Subagent participation

- `arm32_context` verified the ARM64 hypervisor response rename and identified
  several pre-existing, untested risks in `hyp.S`; those risks are recorded in
  the maintained open-issues/current-state notes.
- `signal_audit` checked exec signal semantics, identified the ARM32 fixed-size
  signal-set test hazard that was addressed in the signal regression work, and
  audited all maintained handoff documents for stale state.
- `arm32_image` found the detached ARM64 page-table subtree leak and the overly
  broad physical-alias API, directly causing `945262d` and `f112011`.

## Verification

### ARM64

```sh
make -j4 all
make device.dtb
timeout 120s qemu-system-aarch64 ... \
  -append 'loglevel=7 mm_selftest poweroff_after_test'
```

Results:

- full O0 build passed;
- CFI bank 0 at physical zero and bank 1 both probed;
- memory management: 257 passed, 0 failed;
- userspace `ktest`: 218 passed, 0 failed;
- normal PSCI poweroff.

### ARM32

The first direct architecture switch used `make ARCH=arm -j4 all`. It failed
at userspace link because common `.o` files still contained AArch64 ELF. The
build system does not stamp common objects by architecture.

The retry stayed entirely in the repository output tree:

```sh
make ARCH=arm clean
make ARCH=arm -j4 all
make ARCH=arm device.dtb
timeout 45s qemu-system-arm ... -append 'loglevel=6 mm_selftest'
```

Results:

- clean full O0 build passed;
- CFI bank 0 at physical zero and bank 1 both probed;
- memory management: 257 passed, 0 failed;
- reached `kernel login:`;
- QEMU was then stopped by the intentional outer timeout.

No independent output directory or custom temporary directory was used. The
ARM32 linker emitted its existing wchar-size warnings from `libgcc`. Runtime
also logged the known ARM32 PCI ECAM `EOVERFLOW` for QEMU's 64-bit PCI window;
the rest of device initialization continued.

## Verification boundary

The full ARM64 88-check SMP/bare/debug/memtest/UEFI matrix was not rerun at the
latest source tip. The last extended-driver matrix predates these fixes and had
two SMP-4 shutdown exceptions after all guest tests completed. ARM32 full
userspace still has two known failures and a later signal/sleep timeout from a
previous run. ARM32 SMP, UEFI and current-tip O2 runtime remain unverified.

## Repository hygiene

The ARM64 and ARM32 builds changed `commands.lst` and `kernel.sym.cmd`; both
were restored to `HEAD` before staging. Every commit used explicit paths and
passed `git diff --cached --check`. The worktree was confirmed clean after the
source group and after the two documentation groups.

No push was performed. No history rewrite occurred, so no new backup was
needed. Existing safety references remain:

```text
stash@{0}: backup/pre-arm32-worktree-20260801
backup/pre-split-877456b
backup/pre-split-b3d3aa6
backup/pre-usb-split-57151b8
```

# Out-of-memory handling completion report

## Scope

This round completed the six-item out-of-memory work plan in
[`08-open-issues.md`](08-open-issues.md).  The implementation was kept out of
`kernel_main`: the userspace VMA shrinker registers through
`KERNEL_CONSTRUCTOR`.

The completed areas are:

1. min/low/high physical-page watermarks, bounded direct reclaim, allocation
   context flags, and the shrinker API;
2. deterministic user-task OOM scoring and victim selection;
3. Linux-range `oom_score_adj` handling and protection for unkillable tasks;
4. `SIGKILL` victim delivery, bounded address-space release waiting, and
   allocation retry without reporting physical OOM as `SIGSEGV`;
5. serialized OOM events, recursive/contending allocator suppression, and one
   structured record per event;
6. clean read-only file-backed reclaim, bounded anonymous swap, swap-aware
   clone/remap/unmap/teardown, and high-order physical-page compaction.

## Final reclaim and compaction implementation

- The anonymous backend has 256 fixed page-sized slots.  It does not allocate
  while memory is already scarce, and it accounts slots per address space.
- Swap-out removes the leaf mapping, performs an inner-shareable TLB
  invalidation, returns the physical page, and rolls the slot back if unmapping
  fails.  Swap-in retains the slot until the replacement mapping succeeds.
- Cloning copies swapped pages into independently owned slots.  VMA moves
  relocate slot keys, while unmap and final `mm_unref` discard every remaining
  entry.
- Read-only file-backed mappings are dropped before anonymous swap.  Writable
  mappings are conservatively skipped because this kernel has no dirty-page
  accounting yet.
- Every exclusive order-zero userspace page records its owning `mm` and virtual
  address under the page metadata lock.  Shared/COW, slab, kernel, and
  higher-order pages are not movable.
- Compaction isolates one aligned target from ordinary allocation, pins every
  task sharing each involved address space, migrates movable pages outside the
  target, and splits the resulting free buddy block exactly at the requested
  order.  Failure releases pins and isolation without consuming a page.
- Address-space pins remove ready tasks from the run queue, defer wakes, reject
  tasks still live on another CPU, and also catch a newly started task sharing
  an already pinned `mm`.
- Free buddy tails carry an explicit metadata flag, making candidate
  classification constant-time rather than repeatedly walking every free
  list.

Focused tests cover swap accounting and exact contents, cloned swap entries,
swap-aware `mremap` and `munmap`, a full-backend rollback, clean file refault,
successful and failed migration, high-order allocation, shared-mm task pins,
deferred wakeup, and a new task joining an active pin.

## Clean ARM64 link fix

The first clean ARM64 build after the added code exposed two independent link
limits:

- `set_boot_status` used `adr`, whose +/-1 MiB range was no longer sufficient
  for later text objects.  It now uses `adrp` plus the low-12-bit addend.
- One focused test used an atomic read-modify-write operation, which pulled the
  host toolchain's userspace LSE resolver and its unresolved `getauxval` into
  the freestanding kernel.  Independent release/acquire boolean stores and
  loads provide the required test synchronization without that runtime.

## Validation

- `git diff --check`: passed before staging.
- ARM32 clean in-tree build:
  `make ARCH=arm clean && make ARCH=arm -j4 all device.dtb`: passed.  The only
  linker diagnostics were the pre-existing libgcc wchar-size warnings.
- ARM32 focused TCG boot: memory management self test 319 passed, 0 failed;
  normal PSCI poweroff.
- ARM64 focused four-vCPU TCG boot before the final matrix: memory management
  and scheduler suites passed with zero failures and normal poweroff.
- The host KVM device was verified outside the sandbox, and
  `utils/qemu-accel.sh qemu-system-aarch64` selected `kvm` there.
- Final clean ARM64 KVM command:

  ```sh
  QEMU_ACCEL=kvm QEMU_CPU=host utils/run-tests.sh -q -k -j 4
  ```

  Result: 84 checks, 0 failures.  The one-vCPU initrd memory suite reported
  320 passed, 0 failed; bare and UEFI memory suites reported 319 passed,
  0 failed; scheduler reported 55 passed, 0 failed; filesystem reported
  187 passed, 0 failed; userspace `ktest` reported 587 passed, 0 failed; all
  boots reached poweroff.  Logs are in `/tmp/kernel-tests.8fMiVr`.

## Repository handling

The six OOM tasks were committed as focused source and documentation changes.
The final two implementation commits are:

- `9dfef5b arm64: support distant boot status references`
- `2e8b48c mm: add swap reclaim and compaction`
- `63a007a docs: record swap and compaction completion`

`commands.lst` and `kernel.sym.cmd` remain ignored build outputs.  Neither is a
tracked path, and an all-reference object audit found no historical object
whose path is either name, so no history rewrite was required in this round.
No remote push was performed.

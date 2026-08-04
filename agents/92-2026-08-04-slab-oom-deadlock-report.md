# Slab OOM deadlock report

Date: 2026-08-04

## Symptom

A fork bomb could leave an ARM64 CPU spinning in the kmalloc-128 cache lock:

```text
arch_spin_lock
spinlock_lock
kmem_cache_alloc
mm_slab_alloc
mm_mem_alloc
malloc
zalloc
mm_new
mm_clone
task_fork
sys_clone
```

## Root cause

`kmem_cache_alloc()` held the cache lock while `slab_grow()` called
`alloc_page()`. The buddy allocator can enter reclaim and OOM handling, then
wait for a selected process to release its address space. Releasing that
process's 88-byte `mm_struct` requires the same kmalloc-128 cache lock.

The resulting dependency was:

```text
allocator: cache lock -> OOM victim teardown
victim:    teardown -> cache lock
```

## Fix

Commit `b9c2da8` changes slab growth so that page allocation and free-list
initialization happen without the cache lock. The completed slab is published
under the cache lock, and `kmem_cache_alloc()` retries its lookup after growth.
Concurrent growers may publish more than one valid partial slab, which is safe
and avoids introducing a blocking allocation under the spinlock.

## Verification

- ARM64 incremental build passed.
- ARM32 clean in-tree build passed; only the existing libgcc wchar-size
  warnings were emitted.
- The original unbounded shell fork bomb was run in a 64 MiB, four-vCPU KVM
  guest. More than 70 serialized OOM selections completed, victims were
  released and reaped, and both order-0 and order-4 allocations continued to
  make progress. The run was stopped manually because the workload is
  intentionally unbounded; the kmalloc-128 lock stall did not recur.
- The complete KVM matrix passed with `86 checks, 0 failures`:

  ```sh
  QEMU_ACCEL=kvm QEMU_CPU=host utils/run-tests.sh -q -k -j 4
  ```

- The bounded fork/COW stress test reported:

  ```text
  fork stress: 32 processes, 16384 KiB private memory passed
  ```

- The full userspace run reported `ktest: 588 passed, 0 failed`.
- Retained KVM logs contained no panic, unhandled CPU exception, recursive
  exception, or `FAIL:` line.
- `git diff --check` passed.

The successful full-matrix logs were retained in
`/tmp/kernel-tests.0HAXz9` for inspection.

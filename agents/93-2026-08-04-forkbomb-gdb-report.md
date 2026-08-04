# Fork bomb KVM/GDB report

Date: 2026-08-04

## Test setup

The exact shell command was run in an interactive guest:

```sh
:(){ :&:; };:
```

The guest was started with four vCPUs, 64 MiB of RAM, KVM acceleration, the
matching four-CPU device tree, and a GDB stub on TCP port 1235. Serial output
was retained in `/tmp/forkbomb-qemu-20260804.log`.

## GDB observations

Three stop-and-detach samples were taken with `kernel.elf`:

- `/tmp/forkbomb-gdb-sample1.txt`
- `/tmp/forkbomb-gdb-sample2.txt`
- `/tmp/forkbomb-gdb-sample3.txt`

In the first sample, CPU2 was reclaiming an address space and the other CPUs
were doing COW or page-table teardown. The kmalloc-128 cache was not locked:

```text
size_cache[3].lock.val = 0
size_cache[3].lock.cpu = 0
```

The second sample was taken after the OOM event counter had advanced to 199.
All eight size-cache lock values were zero. The fork bomb continued generating
OOM events between samples; the serial log reached event 368 before the VM was
stopped.

The third sample showed the only persistent lock wait:

```text
CPU2: arch_spin_lock -> mm_reclaim_address_space
mm_struct lock.val = 1
mm_struct lock.cpu = 0
size_cache[3].lock.val = 0
```

CPU0 was already stopped in `cpu_freeze()` after the kernel panic, so this
`mm_struct` lock wait is a secondary consequence of the panic, not the slab
cache lock inversion from the original report.

## Separate failure exposed by the workload

At guest time 46.354 seconds the kernel reported:

```text
PANIC: Attempted to kill init! exitcode=0x00000089
```

CPU0 then entered `cpu_freeze()`. Other vCPUs continued to emit OOM and
allocation-failure messages until the external test process terminated QEMU.
This PID 1 exit/panic path is independent of the kmalloc-128 deadlock and was
not changed in this diagnostic round.

## Conclusion

The original slab deadlock did not recur under the exact fork bomb in a KVM
guest. OOM reclaim made progress for hundreds of events, and every sampled
size-cache lock was released. The remaining panic and the post-panic
`mm_struct` lock owner should be tracked as a separate task.

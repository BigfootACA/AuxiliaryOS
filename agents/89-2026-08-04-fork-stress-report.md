# Bounded fork stress test report

Date: 2026-08-04

## Outcome

A guest-only bounded fork bomb is now available through the
`fork_stress_test` kernel command-line option. It builds a five-generation
exponential process tree, producing 32 userspace processes without exposing
the host to an unbounded process workload.

Each process keeps a 512 KiB anonymous mapping resident and writes a
PID-specific value to every page after each fork. This forces copy-on-write
faults and private physical-page allocation throughout the tree. Two inherited
pipes form a barrier so all 32 processes exist before they are released into
256 rounds of scheduler yields. Every process validates its private contents
and reaps only its direct children, causing the tree to unwind from the leaves.

The root applies a 10-second monotonic deadline and a bounded polling fallback.
Closing the release pipe is the failure path, allowing descendants waiting at
the barrier to observe EOF and unwind instead of remaining indefinitely.

The init path accepts `--fork-stress`, and `kernel_init_task` selects it when
`fork_stress_test` is present. This mode powers off after completion. The full
QEMU harness contains one dedicated four-vCPU case and requires the exact
success line:

```text
fork stress: 32 processes, 16384 KiB private memory passed
```

## Allocator bug found and fixed

The ARM32 stress run exposed repeated attempts to free objects from a page that
had already returned to the buddy allocator. The smallest slab class holds 256
objects, but `page.inuse` was an 8-bit field. Allocating the 256th object wrapped
the count from 255 to zero, so the first subsequent free incorrectly treated
the slab as empty while 255 objects were still live.

`page.inuse` is now 16 bits. Reserved fields were rearranged so the following
pointer fields retain their previous offsets on both ILP32 and LP64. The memory
self-test now fills the complete 16-byte slab class and verifies that the full
page reports all 256 live objects before freeing them.

## Verification

All builds used the repository output directory; no separate build directory
was created.

- ARM64 clean build: `make clean && make -j4 all`
- ARM64 focused KVM boot: four vCPUs, 32 processes, 16 MiB private pages,
  successful recursive reaping and automatic poweroff
- ARM32 clean build: `make clean && make ARCH=arm -j4 all`
- ARM32 TCG fork stress: completed with the slab warning eliminated
- ARM32 memory self-test: `320 passed, 0 failed`
- Final KVM matrix: `QEMU_ACCEL=kvm QEMU_CPU=host utils/run-tests.sh -q -k -j 4`
- Final result: `PASS: 86 checks, 0 failures`

The retained final matrix logs are under `/tmp/kernel-tests.C7TtM4`. The fork
case powered off at about 5.81 seconds including boot, while the actual stress
work completed at about 5.76 seconds.

The ARM32 four-vCPU QEMU configuration still reports its pre-existing failure
to start secondary CPUs and therefore executes the userspace workload on CPU0.
The ARM64 KVM case started all four CPUs and supplies the actual SMP scheduler
pressure coverage.

## Commits

- `472f468 mm: prevent smallest slab live-count overflow`
- `5c9e847 test: add bounded fork and memory stress workload`

No changes were pushed. `commands.lst` and `kernel.sym.cmd` remain ignored
build products and were not added to any commit.

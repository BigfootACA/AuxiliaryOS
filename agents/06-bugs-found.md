# Bugs found

Recorded with the evidence that identified each defect, because the diagnostic
method usually transfers better than the fix. Unless explicitly listed in
`08-open-issues.md`, these bugs are fixed.

## Critical: SP_EL1 leaked 48 bytes per EL0 exception

**`kernel/arch/arm64/cpu/vectors.S`.** The EL0 exit path never restored SP_EL1,
so every exception from user mode consumed 48 bytes of kernel stack that was
never given back.

Arithmetic: 48 bytes against a 64 KiB stack dies after about 1365 syscalls, and
kinit makes roughly 2000. That predicted the crash before it was observed.

Proof: log SP_EL1 on every trap and look at the trend across 1969 traps —
monotonic descent before the fix, dead flat after.

```asm
0:	msr sp_el0, x2
	add sp, x27, #0x340 // sizeof(cpu_context)
	b 2f
```

## Critical: interrupt during return-to-EL0 clobbered ELR_EL1/SPSR_EL1

Those two registers are architectural state that *any* exception overwrites. The
window between loading them and executing `eret` was interruptible, so a timer
tick landing there destroyed both and the `eret` went somewhere arbitrary.

Diagnosed from a register dump that made no sense: a kernel PC alongside a user
LR and frame pointer.

Fix: `msr daifset, #0xf` at the top of `arch_enter_user` and `arch_user_return`,
with comments explaining why. **2 failures in 24 boots → 0 in 48.**

## Critical: ESR_EL1 read unconditionally on IRQ

ESR_EL1 is only defined for *synchronous* exceptions. The vector read it on
every entry, so on an IRQ it held whatever the previous synchronous exception had
left. Consequence: the first timer interrupt after any `svc` would have
re-executed that syscall.

## Critical: `arch_task_switch` did not save DAIF

A task switched out with interrupts masked, then switched back in, resumed with
whatever DAIF the *other* task had. An idle loop that inherited a masked state
would never see another timer interrupt.

## Every user process leaked its page tables

`task_free()` never released `t->mm`.

## `task_fork` read 1216 bytes past the trap frame

Straightforward over-read of the saved frame.

## `mm_protect_area` was wrong twice over

It did not split regions, and it returned success for ranges that were not
mapped at all.

## `file_pread` / `file_pwrite` clobbered the handle position

The whole point of the `p` variants is that they do not. They did.

## Two use-after-free reads

- `task_start` logged `t->name` *after* publishing the task, so another CPU
  could have freed it.
- `task_fork` returned `child->pid` after `task_start`, same race.

## `task_find()` declared but never implemented

A link-time landmine waiting for the first caller.

## The `kmem_cache_*` API was invisible

Hidden behind an undefined `HAVE_kmem_cache`. See `03-conventions.md` on the
`HAVE_*` gating.

## UEFI boot had never worked

Four independent problems, any one of which was fatal — a 2 MiB `memalign` out
of a 111 KiB pool, ACPI-only firmware with no device tree, no initrd, no command
line. Plus an invalid PE `SectionAlignment`. Detail in `05-work-log.md` §12.

---

# Performance work

| Thing | Before | After |
|---|---|---|
| Log, per line | 3.9 ms rising to 5.9 ms | flat 0.46 ms |
| Scheduler run queue | O(N) | O(1) |
| Wait queues | O(N) | O(1) |
| Physical map normalize | O(N³) | O(N²), one pass |
| tmpfs directory lookup | O(N) list walk | hashed |
| tmpfs readdir | rescan from head | cursor |

---

# Recent device and userspace compatibility defects

## TTY core hardcoded Linux device names

The first TTY implementation created `ttyS0`, `ttyAMA0`, and `tty1`-`tty7`
inside `tty.c` regardless of which hardware existed. That made the device tree
lie and coupled a generic framework to specific drivers.

Fix: `serial_driver.tty` owns the prefix, index, major, minor, and count. The
TTY core enumerates probed drivers and materializes only what they describe.
The regression that matters is negative as well as positive: QEMU PL011 must
have `ttyAMA0` and must not have a fabricated `ttyS0`.

## A single ktest shell argument crossed the exec copy limit

The extended toolbox regression grew past 4096 bytes as one `/bin/sh -c`
argument. The child never entered the shell and exited through the exec-failure
fallback with 127; `/tmp/toolbox2.out` was never created. This looked like all
new applets failing at once.

Evidence came from the absence of any shell/applet diagnostic and from
`kernel/task/syscall.c`, whose user-string copy buffer is 4096 bytes. The tests
were split into independent short scripts. Do not "fix" this by silently
raising a test-only limit; keep exec boundary tests separate from applet tests.

## Long-option values beginning with `--` were transformed twice

The common long-option expander originally rewrote an option requiring a value
but left its separate value for the next loop iteration. Therefore
`grep --regexp --count` transformed `--count` into `-c` instead of treating it
as the literal pattern.

Fix: a recognized value-taking option consumes the next argv entry regardless
of its leading characters. A ktest regression covers this exact case.

## `seq -s,` was rejected while `--separator=,` worked

The long-option parity test compared attached short form `-s,` with the long
form and exposed that `seq` only accepted `-s ,`. GNU coreutils and BusyBox both
accept the attached spelling. The parser now accepts attached and separate
values, including an explicitly empty separate separator.

## `timeout` compiled alone but failed final linkage

The initial applet used `strtod`; a compile-only check passed, but this
freestanding userspace libc does not export `strtod`, so toolbox linkage failed.
The applet now has a bounded decimal/exponent parser and remains below the
300-line file limit. This is why new applets need a full toolbox link, not only
`gcc -c`.

---

# Driver subsystem and VirtIO defects

From the committed driver rounds. See
[`09-driver-subsystems.md`](09-driver-subsystems.md).

## Critical: probe ran holding two locks, and consumers re-took both

This is the most valuable entry in this file, because it produces **no output at
all** — no panic, no exception, no message. The kernel simply stops. Neither the
log nor a register dump points at it.

`device_probe_all()` was generated by `spinlock_lock_func`, so it held the
global `devs_lock` for the whole walk. Inside that walk, `probe_one()` ran under
`spinlock_with_val(&dev->lock, ...)`. Every `probe` callback therefore executed
with **both** the registry lock and its own device lock held.

That is fine until a driver has a dependency, which is exactly what the new
provider/consumer subsystems introduced:

| Consumer call | Ends up in | Wants |
|---|---|---|
| `dma_alloc_coherent` → `dma_is_coherent` | `device_get_fdt(dev)` | `dev->lock` |
| `clk_get` | `device_find_by_node()` | `devs_lock` |
| `gpiod_get`, regulator supply lookup | `device_find_by_node()` | `devs_lock` |

The spinlocks are not recursive, so the first driver with a provider dependency
stops the machine.

Two symptoms, same root cause:

- VirtIO hung the instant virtio-blk allocated its first ring, before
  `setup_queue` ever ran — that is the `dev->lock` path.
- PL061 hung immediately after `fw-cfg` probed, before printing anything — that
  is the `devs_lock` path via `clk_get(dev, "apb_pclk")`.

Diagnosis method that worked: the log stops at a device boundary and never
resumes, while a boot without that device continues normally. Bisect by which
device is last to print, then read what its probe calls, then check whether any
of it re-enters the device registry.

Fixes:

- `dma_is_coherent()` now uses `device_get_fdt_locked()`. Verified — this is
  what let virtio-blk enumerate.
- `device_probe_all()` no longer takes `devs_lock`. This is safe because the
  generic registry only grows during `driver_scan_all()`, which finishes before
  probing. The change is committed in `3eda783` and passed later full matrices.

General rule: a callback already holding its current `dev->lock` must use the
matching `_locked` accessor for that device. Global provider lookups are valid
now that probe callbacks no longer run under `devs_lock`.

## `mmio_reads()` with an allow mask of 1 permits no access width

`vmmio_read_config()` originally called `mmio_reads(..., 1)`, intending
byte-at-a-time access. But `mmio_reads` tests `has_bit(allow, 64/32/16/8)`, and
`has_bit` is bitmask *equality*, not overlap. An allow mask of `1` matches no
width, so the helper aborts.

Caught by reading the helper rather than at runtime, because the call site was
on the capacity read that only executes after a device registers successfully.
Now an explicit `mmio_read8` loop, which is also what the PCI transport does.

## QEMU `virtio-blk-device` is legacy by default

Two hours could be lost here. The transport is modern-only and correctly
returned `ENOTSUP`, which reads like a driver bug. It is not:

```
WARN: virtio-mmio: device 2 reports legacy version 1 (only modern v2 supported)
```

QEMU's MMIO VirtIO defaults to transport version 1. `-global
virtio-mmio.force-legacy=false` makes it advertise version 2. The lesson is to
log the actual register value on an unsupported-version path; the original code
returned `ENOTSUP` silently and gave nothing to work with.

## `clk_set_parent` leaked the old parent's references

Switching the parent of a clock that was already prepared and enabled moved the
hardware over but not the reference counts, so the disable path walked the new
parent and the old gate and root stayed on forever.

Caught by the clock selftest, which checked the gate register bit and the root's
counts after `clk_disable_unprepare` — the assertions that survive a parent
switch, not just the ones that pass on a straight-line path.

`clk_set_parent` now takes references on the new parent first, switches, then
drops the old parent's, and rolls back if the callback fails.

## Generic clock initializers left `clk_hw` uninitialized

`clk_fixed_rate_init` and friends assigned only the fields they cared about into
a caller-supplied stack object, leaving `num_parents`, `parents`, and the
reference counts as stack garbage. `hw_parent()` then indexed a garbage pointer
array and took an unhandled exception.

All the generic initializers now zero the whole concrete object first.

## PCI ECAM probe failed `EINVAL` on a resource that was not there yet

The host bridge sits under `simple-bus`, and device scanning happens before the
parent bus adds its translated child resources, so `dev->res` was empty at probe
time and the early check rejected it.

`ecam.c` now parses the host node's `reg` with the parent's address and size
cells and calls `device_mem_add_locked()` when `dev->res` is absent.

## Unused VirtIO MMIO slots produced 31 spurious warnings

Every empty transport slot logged `add device memory failed: File exists`.
`mm_add_device_mem_locked()` returns `EEXIST` when a containing MMIO reservation
already exists, which is a normal outcome and not a failure. Only genuine errors
warn now.

The empty slots themselves are correct behaviour: QEMU always describes 32
`virtio,mmio` nodes and a driver must return success quietly when `DeviceID` is
zero, not mark the device failed.

## VirtIO transport and function driver fought over one private pointer

`virtio_device` had a single `priv`. The PCI transport stored its own state
there; `virtio-blk` then overwrote it during probe, so the next PCI transport
callback dereferenced a block device as if it were transport state.

Now `priv` belongs to the transport and `driver_data` belongs to the function
driver. Worth remembering as a design rule: a device object shared by two layers
needs one private slot per layer.

## `pci_irq_vector()` returns a positive errno on failure

Unfixed, and a live trap. It returns a non-negative IRQ on success but
`return EINVAL` — positive — on failure, so a `< 0` test treats a failure as
IRQ 22. The VirtIO PCI transport avoids the path by only calling it after
`pci_alloc_irq_vectors` returns exactly 1, but the API itself is still wrong.

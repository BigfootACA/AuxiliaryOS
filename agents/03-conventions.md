# Conventions and traps

House rules that are not obvious from reading a single file. Most of these were
learned by breaking something.

## Headers gate on `HAVE_*`, so include order matters

Headers in this tree guard their declarations behind `HAVE_*` macros that other
headers define. A header included in the wrong order silently exposes nothing,
and you get "implicit declaration" or "unknown type name" for something that is
obviously right there.

Symptoms seen: the whole `kmem_cache_*` API invisible because `HAVE_kmem_cache`
was never defined; `#error no static_assert` from `limits.h` because `assert.h`
had not been included yet.

When adding includes to a new file, **copy the include block from a sibling
file in the same directory** rather than adding what looks necessary. That is
how `memtest.c` was fixed — by matching `selftest.c`.

Corollary: deleting a header can break unrelated files that were relying on it
transitively. Deleting `include/efi/efi_context.h` required adding explicit
includes to `kernel/uefi/loader/uefi_loader.h` (`<efi/efi_spec.h>`,
`<efi/protocols/simple_filesystem.h>`), `kernel/uefi/lib/utils.c`, and
`kernel/uefi/lib/guid.c`.

## Never log while holding a subsystem lock

`log_*` allocates. If the lock you hold is one the allocator needs, you
deadlock. The concrete case: `panic()` → log → allocate → `page_lock`, inside
code that already holds `page_lock`. It presents as a boot hang, not a crash.

Pattern to use instead: record what you want to say into a struct, release the
lock, then report.

The same hazard shows up in tests: a `check()` between two samples of a counter
perturbs the counter, because `check()` logs and logging allocates. Sample
everything first, report afterwards.

## A `probe` callback must not re-take its device lock

Probe runs with the current device's own lock held. Older code also held the
global `devs_lock` across callbacks; that recursion is fixed, and provider
lookups through `device_find_by_node()` are now allowed. The device lock is
still non-recursive, so an accessor that retakes `dev->lock` stops the machine
silently: no panic, exception, or log line.

Concretely, from inside `probe`:

- use `device_get_fdt_locked()`, never `device_get_fdt()`
- `clk_get`, `gpiod_get`, regulator and similar provider lookups may use the
  global registry, but must not acquire the current device's lock again

This bit VirtIO and PL061 in different ways. See
[`06-bugs-found.md`](06-bugs-found.md) for both. If a boot stops at a device
boundary with no further output, suspect this before suspecting the driver.

## Positive and negative errno both exist, in the same headers

Not a style preference — a real trap, because the two conventions sit next to
each other:

| API | Failure |
|---|---|
| control APIs, subsystem APIs | positive errno |
| pointer-returning APIs | `NULL`, with `errno` set |
| `of_parse_phandle_with_args` and the phandle family | positive errno |
| `of_read_u32` and the older scalar readers | **negative** libfdt errors |
| serial read/write | negative errno |
| `pci_irq_vector` | positive `EINVAL` on failure, non-negative IRQ on success |

That last one is a live bug, not a convention. Do not copy it.

Never write a single `< 0` test spanning the OF phandle helpers and the OF
scalar readers.


## Logging source files need `#define TAG` before their includes

Log macros use `TAG` to label output. A file that calls `log_*` without defining
`TAG` and without including `kernel/log.h` will not compile. If a new function
adds logging to an existing file, check that the file has both rather than
assuming another include supplies them transitively.

## Format macros, not printf specifiers

Sized types print through macros so the same source works regardless of the
underlying typedef:

| Macro | For |
|---|---|
| `FMT_H64` = `"llx"` | 64-bit hex |
| `FMT_S` = `"zu"` | `size_t` |
| `FMT_HN` | `uintn_t` in hex |
| `FMT_UN` | `uintn_t` unsigned |

Used as `log_info("size %"FMT_S" bytes", n)`.

## Varargs do not widen

A bare `-1` passed through varargs is an `int`, not a `uintn_t`. The `lseek(-1)`
test failed for exactly this reason. Write `(uintn_t)(intn_t)-1`.

## Stack budget is enforced

`-Werror=stack-usage=4096`. A large local array is a build failure, not a
runtime surprise. Allocate or use a static.

## SPDX headers

Every file opens with the copyright block and
`SPDX-License-Identifier: LGPL-3.0-or-later`. New files should match.

## Coding style

Dense — no space after keywords or around most operators, e.g.
`if(unlikely(!st||!st->cfg_table))return;`. Tabs for indentation. `unlikely()`
and `likely()` used liberally on error paths. Match the surrounding file.

The shell and toolbox have an additional structural rule: no individual source
file may exceed 300 lines. Split by behavior (`parser_list.c`, `ls_format.c`,
`date_parse.c`, and so on) instead of compressing multiple statements onto one
line to satisfy the limit cosmetically.

## Long-option normalization

`user/toolbox/longopts.c` converts supported GNU/BusyBox long options to the
short forms implemented by each applet. Add mappings only for real behavior;
an accepted no-op option is worse than an explicit unsupported-option error.

A long option that requires a value must consume the following argv entry even
when it begins with `--`. For example, `grep --regexp --count` means the pattern
is literally `--count`; it must not be transformed into `grep -e -c`.

## Testing conventions

- Suites are opt-in via the command line so a normal boot stays quiet.
- Do not assert on fixed iteration counts across CPUs. `test_fd_fork` raced
  because it assumed 200 yields was enough on 4 CPUs; it now waits for the
  shared file position to actually move.
- Guard assertions that depend on log volume. The log ring eviction test failed
  at `loglevel=6` because verbose lines were filtered and nothing was stored —
  it now checks `log_stored_bytes()` advanced before asserting eviction.
- Freeing a slab's last object returns the page to the buddy allocator, so a
  "freed object is reused" test must hold one object alive for the duration.
- The exec syscall currently copies each argv/environment string through a
  4096-byte buffer. Split long `sh -c` test programs into separate children;
  otherwise exec fails before the shell can create any diagnostic output.

## git

`commands.lst` and `kernel.sym.cmd` are generated and normally show up dirty.
Do not commit routine churn from either file; after verification, restore them
to `HEAD` unless changing build metadata is the task. Stage explicit paths for
each functional commit rather than using `git add -A`. Handoff notes under
`agents/` are tracked documentation and belong in documentation commits, not
source commits.

`git merge` with no branch argument exits 128 here. Always name the branch.

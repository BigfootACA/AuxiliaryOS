# GPIO Userspace Linux ABI Report

Date: 2026-08-02

## Scope

This round audited and updated only the following GPIO userspace sources:

- `user/ktools/gpio-common.c`
- `user/ktools/gpio-values.c`
- `user/ktools/gpio-legacy.c`

No kernel source, `user/ktest/main.c`, build output, commit, or remote branch was
modified by this subtask.

## Linux ABI References

The behavior was checked against:

- `/mnt/linux-mainline/include/uapi/linux/gpio.h`
- `/mnt/linux-mainline/tools/gpio/gpio-event-mon.c`
- `/mnt/linux-mainline/Documentation/userspace-api/gpio/gpio-get-lineevent-ioctl.rst`
- `/mnt/linux-mainline/Documentation/userspace-api/gpio/gpio-v2-get-line-ioctl.rst`
- `/mnt/linux-mainline/drivers/gpio/gpiolib-cdev.c`

Linux requires drive flags (`OPEN_DRAIN` and `OPEN_SOURCE`) to be used only
with output lines. Event requests are input requests, so both the deprecated
v1 line-event ioctl and the v2 line-request ioctl reject either drive flag
with `EINVAL`. Mainline's `gpio-event-mon` still parses `-d` and `-s`, but the
resulting request is invalid. The ktools wrapper now rejects those options
explicitly instead of silently discarding them.

## Changes

### Chip paths

`ktool_gpio_open_chip()` now checks the return value from `strlcpy()` for an
explicit path. Paths that do not fit its 64-byte buffer fail with
`ENAMETOOLONG`; they are no longer silently truncated and opened under a
different name.

### Repeated line configuration options

The `gpioget` and `gpioset` bias parser now clears all mutually exclusive bias
bits before applying the newly parsed value. The `gpioset` drive parser does
the same for open-drain/open-source, including clearing both bits for
`push-pull`. Consequently, repeated valid options use last-one-wins semantics
and cannot construct a Linux-invalid combination.

### Toggle sequences

`gpioset --toggle` now rejects empty sequences, leading commas, adjacent
commas, and trailing commas with `EINVAL`. The existing maximum length,
maximum item count, unit, and overflow checks remain in place.

### Legacy tools and descriptor ownership

- `gpio-event-mon -d` and `gpio-event-mon -s` now report that drive mode is
  invalid for event input lines and return failure.
- `gpio-hammer` closes the chip descriptor when line request fails.
- `gpio-hammer` closes both the request and chip descriptors when a set-values
  ioctl fails.
- `gpioset --daemonize` closes both descriptors on `fork()` failure, in the
  returning parent, and on `setsid()` failure. The child retains its inherited
  request descriptor, so the GPIO values remain owned as intended.

A separate read-only subagent audit found no other descriptor leaks in the
three scoped sources. In particular, GPIO resolution and collection close all
temporary chip descriptors, and all `gpioget` request paths are balanced.

## Verification

Strict `-fsyntax-only` compilation passed for all three changed sources using
the repository's freestanding, `-Wall -Wextra -Werror`, stack-usage, and user
flags on both targets:

- ARM32: `arm-none-eabi-gcc`, Cortex-A7/soft-float configuration
- ARM64: `aarch64-linux-gnu-gcc`, ARMv8-A/Cortex-A53 configuration

GCC `-fanalyzer` compilation to `/dev/null` also passed for all three sources
on ARM32 without diagnostics. `git diff --no-index --check` emitted no
whitespace diagnostics for the three currently untracked sources; its status
was 1 only because each source differs from `/dev/null`.

The shared worktree remained dirty with concurrent GPIO, MTD, PCI, USB, and
ktools integration work. This subtask therefore did not run an object-producing
full build or create a commit. The parent integration task owns the clean
in-tree architecture builds, runtime tests, functional commit split, and final
clean-worktree checks.

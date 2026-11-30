# LEDs on the bus

Design date: 2026-12-01. Source baseline: `ac527f30c` (`feat/qcs7790-smp2p`).
Status: revision 2, for review by two non-author model families. Revision 1
(`60d931366`) was reviewed by DeepSeek V4 Flash and GPT-6 Luna; their nine
findings were the same nine, answered in appendix A. Nothing is implemented.

## 1. Problem

AuxOS has an LED class (`include/kernel/interaction/led.h`,
`kernel/drivers/interaction/leds/core.c`): drivers register `led_device`s,
and the kernel can set brightness, a software trigger (none, default-on,
timer, heartbeat, pattern) and hardware patterns. Nothing outside the kernel
can reach it: there is no bus object and no sysfs file.

The handheld that motivates this has an RGB indicator on its PMIC's light
pulse generator: three `led@1..3` children of the LPG with `color` 1, 2, 3
and labels `red`, `green`, `blue`, which `qcom-lpg` registers. Its vendor OS
gives apps `/sys/class/leds/{red,green,blue}/brightness`, mode 0666, with no
kernel policy.

What the LEDs show by default (charging, notifications) is a policy for user
space and is not decided here.

## 2. Core changes

1. **The LED's own node.** `led_device` gains `of_node node`: the LED's own
   firmware node, zeroed when it has none. `qcom-lpg` and `qcom-qpnp-rgb` set
   it to the child node they register (today they keep only the parent
   `device`). Nothing else reads it.

2. **One manual brightness operation.** `led_set_brightness_manual(led, value)`
   takes `led_trigger_lock`, stops the blink worker, clears a hardware pattern
   through `pattern_clear` when one is active, sets the trigger to none, then
   takes `led->lock` and applies the brightness, releasing both after. The lock
   order is the core's existing one (`led_trigger_lock`, then `led->lock`). No
   other writer can run between clearing the trigger and setting the value,
   and no worker step follows it. A failed `pattern_clear` returns its error
   with nothing changed. `led_set_brightness()` keeps its meaning for kernel
   callers.

3. **A blink setter.** `led_set_blink(led, on_ms, off_ms)`, each 1 to 10000,
   stores both delays under `led_trigger_lock` and `led->lock`. When the
   trigger is `timer`, it restarts the worker at step 0, so the new delays
   apply at once; with any other trigger they are kept for a later `timer`.
   Heartbeat timings are fixed and patterns carry their own. The worker reads
   both delays with atomic loads. A delay of 0 in the structure keeps meaning
   "the default" (500 ms) for drivers that never set one; reads report the
   effective value.

4. **The hardware pattern encoding.** Every in-tree `pattern_set` (qcom-lpg,
   qcom-qpnp-rgb) takes pairs: `{b, t}` then `{b, 0}` per step, an even count
   of at least 4 and at most 128 entries. `led.h` documents this as the core's
   pattern format. The bus method (3.2) takes logical steps and writes pairs.
   There is no software fallback: an LED without `pattern_set` and
   `pattern_clear` reports patterns as unsupported.

5. **Change notification.** The core calls `led_bus_changed(led)` after every
   successful state change made through it: registration with a default
   trigger, `led_set_brightness()`, `led_set_brightness_manual()`,
   `led_set_trigger()`, `led_set_pattern()`, `led_set_blink()`. Worker blink
   steps are not state changes (the trigger and the set brightness do not
   change) and send nothing.

6. **Publication hooks.** `led_device_register()` publishes the object after
   the LED is registered; `led_device_unregister()` withdraws and drains it
   (3.3) before any hardware teardown, and republishes it if the unregister
   then fails and leaves the LED registered.

## 3. The bus object

### 3.1 Path

A root collection `/kernel/led`, prepared once. Each LED's object is
`/kernel/led/<name>`, the name escaped as `kobject_bus_path()` does, from a
copy of the name taken at publication (at most 63 bytes, as the drivers'
name buffers; longer names are not published). The path buffer is 256 bytes,
enough for 63 bytes escaped three to one. A publication failure (name too
long, `ENAMETOOLONG`, a collision, `ENOMEM`) logs one warning and leaves the
LED registered and usable in the kernel, without an object; it is not rolled
back.

### 3.2 Members

| Member | Kind, mode | Contents |
|---|---|---|
| `Info` | property, 0444 | `name`; `max_brightness`; from the LED's own node, each only when present: `color` (the LED binding's number), `function` (string), `label`; `triggers`: none, default-on, timer, heartbeat, and pattern only when the LED has a default pattern; `pattern`: `{supported, max_steps: 64}` |
| `Brightness` | property, 0644, reviewed | the set brightness, 0 to `max_brightness`; a write is `led_set_brightness_manual()` |
| `Trigger` | property, 0644, reviewed | one of `Info.triggers`; others `EINVAL`, pattern without a default `ENOTSUP` |
| `Blink` | property, 0644, reviewed | `{delay_on_ms, delay_off_ms}`, effective values; a write is `led_set_blink()` |
| `Pattern` | method, 0700 | `{steps: [{brightness, delta_ms}], repeat}`: 2 to 64 steps, each brightness at most `max_brightness`, each delta 1 to 65535 ms, repeat 1 (once) or -1 (forever); written as pairs (2.4) to `led_set_pattern()`; `ENOTSUP` without pattern support |
| `Changed` | channel, 0444 | a full snapshot per change: `sequence`, `monotonic_ns`, `brightness`, `trigger`, `delay_on_ms`, `delay_off_ms` |

Writers are root only (0644 properties, the 0700 method: the bus grants
methods to uid 0 or a mode with the execute bit). Letting apps light LEDs is
a user-space service's job; the kernel does not grant 0666 as the vendor OS
does. Flash LEDs' strobe and current are not exposed.

### 3.3 Lifetime

The object follows the backlight's protocol
(`kernel/drivers/interaction/display/backlight/ipcbus.c`): a reference count
starting at 1, a `removed` flag and a wait queue. Every handler and every
`led_bus_changed()` takes a reference, refuses with `ENODEV` once `removed`
is set, and drops it when done. Withdrawal sets `removed`, destroys the
members, removes the object from the collection, and waits until only its own
reference remains; then the LED's teardown may run. A `Pattern` call or a
`Changed` send in flight therefore finishes before the driver's state goes.

## 4. Tests (QEMU, generic code)

A fixture tree with one LED parent and child nodes, and fixture
`led_device`s with recording ops (a pair-checking `pattern_set` like the
real drivers'):

- publication: the object appears on register and goes on unregister; `Info`
  carries `color`, `function`, `label` from the child node and omits each when
  absent; a 63-byte name publishes, a 64-byte one does not and the LED still
  works; an escaped name gets its escaped path;
- modes: `Info` and `Changed` 0444, properties 0644, `Pattern` 0700; a
  non-root caller gets `EACCES` on each property write and on `Pattern`, root
  succeeds;
- `Brightness`: in range sets it and clears a timer, heartbeat or pattern
  trigger, with no later worker step changing it; out of range `EINVAL`;
- `Trigger`: each offered name; pattern without a default `ENOTSUP`; an
  unknown name `EINVAL`;
- `Blink`: values reach the timer; a change while blinking applies at once;
  0 and 10001 refused; reads give 500 for an unset delay;
- `Pattern`: 2 and 64 steps reach `pattern_set` as pairs; 1 or 65 steps, a
  zero or 65536 delta, a brightness over the maximum, and repeat 2 are
  refused; an LED without pattern ops gives `ENOTSUP`;
- `Changed`: one snapshot per accepted write and per kernel-side
  `led_set_trigger()`; none per blink step;
- lifetime: an unregister while a `Pattern` call is held in the fixture's
  `pattern_set` waits for it; a failing `pattern_clear` at unregister leaves
  the LED registered and its object republished.

## 5. On the device

One RAM boot: `/kernel/led/red`, `green`, `blue` exist with `color` 1, 2, 3;
`Brightness` 255 on each lights that colour and 0 turns it off;
`Trigger heartbeat` blinks; a two-step `Pattern` runs. A person confirms the
light, or the LPG's registers read back through the driver confirm it.

## 6. Open

- The default behaviour (charging, low battery, notifications), for the user
  to choose, in a user-space service.
- Whether apps get a mediated way to set colours.

## Appendix A. Review of revision 1 (DeepSeek V4 Flash and GPT-6 Luna)

Both reviews raised the same nine findings, in the same order.

| # | Finding | Answer |
|---|---|---|
| 1 | No per-LED DT provenance | `led_device.node`, set by both drivers; keys omitted when absent; tested both ways (2.1, 3.2, 4) |
| 2 | `Pattern` mode 0600 | 0700, with root and non-root calls tested (3.2, 4) |
| 3 | Brightness and trigger not atomic | One core operation under `led_trigger_lock` then `led->lock` (2.2) |
| 4 | No blink setter or synchronization | `led_set_blink()`, restart while blinking, atomic reads, effective defaults (2.3) |
| 5 | Pattern capability and encoding | Pairs documented as the core format; logical steps on the bus with bounds; `ENOTSUP` and `Info.pattern` without support; no software fallback (2.4, 3.2) |
| 6 | Removal races | The backlight's reference, `removed` and drain protocol; withdrawal before teardown; republish on a failed unregister (2.6, 3.3) |
| 7 | `Changed` misses kernel changes, no payload | Core-called after every state change, a full snapshot with a sequence; worker steps excluded (2.5, 3.2) |
| 8 | Path publication and failure | `/kernel/led` root, 63-byte copied name, 256-byte path, failure logged and not rolled back (3.1) |
| 9 | Tests cannot validate the contract | Child nodes, modes, pairs, bounds, kernel changes, lifetime and names tested (4) |

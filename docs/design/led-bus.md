# LEDs on the bus

Design date: 2026-12-01. Source baseline: `ac527f30c` (`feat/qcs7790-smp2p`).
Status: revision 10, for review by two non-author model families. Revisions 1
(`60d931366`) and 2 (`be69d4222`) were reviewed by DeepSeek V4 Flash and
GPT-6 Luna, who agreed on every finding; appendix A answers revision 1's
nine and appendix B revision 2's five. Revision 3 (`069ce4103`) was reviewed
by Flash and Luna; appendix C answers Flash's three and appendix D Luna's
five. Revision 4 (`754414c93`) answered Flash's before Luna's arrived.
Revision 5 (`048f0716a`) was reviewed by both, who raised the same three
findings; appendix E answers them. Revision 6 was reviewed by both, who
again raised the same two; appendix F answers them. Revision 7 was
reviewed by both, who raised the same two again; appendix G answers them.
Revision 8 was reviewed by Flash; appendix H answers its two. Revision 9
was reviewed by Flash and Luna; appendix I answers their findings.
Nothing is implemented.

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
   takes `led_trigger_lock`, stops the blink worker, then takes `led->lock`
   and, under it, clears an active hardware pattern through `pattern_clear`
   and applies the brightness, releasing both after. The lock order is the
   core's existing one (`led_trigger_lock`, then `led->lock`), and the clear
   runs under `led->lock` as the core's own clears do. No other writer runs
   between clearing the trigger and applying the value, and no worker step
   follows it. Refusals come first: under `led->lock` the operation checks
   that the LED is registered and not unregistering (`ENODEV`) and that no
   flash strobe is active (`EBUSY`) before it stops anything, and a refusal
   there returns with nothing changed and no `Changed`. The worker is then
   stopped with `led->lock` released (a worker step takes it), and the checks
   are made again when `led->lock` is retaken; a refusal at that point is
   handled like a failed write from the old trigger: the old worker is
   restarted, and if it will not restart, the rule for a worker that will
   not restart applies. Failures:
   - a failed `set_brightness` is not atomic in hardware: the LPG's setter,
     for one, writes several registers before it can fail. So after any failed
     write the core does not assume the output is unchanged; it restores a
     known one, as each case below says;
   - from `timer` or `heartbeat`, a failed `set_brightness` restores the
     trigger and restarts the worker, whose next step drives the output
     again: the set state is unchanged, the error is returned, no `Changed`;
   - from `pattern`, the hardware pattern may already be gone (the LPG's
     clear itself writes the channel, and can fail part way). Any failure after
     `pattern_clear` began leaves a defined partial state: trigger none, and
     the unknown-output rule below, with its one `Changed`;
   - from none or default-on, the core reapplies the previous set
     brightness. If that succeeds, the set state is unchanged, the error is
     returned, no `Changed`. If it fails too, the output is unknown, and the
     unknown-output rule below applies.

   **The unknown-output rule.** A driver's `get_brightness` is not trusted
   to tell the hardware's truth after a failed write (qcom-lpg's returns the
   value cached by its last successful set), so the core never reads back.
   It sets the trigger to none and makes one `set_brightness(0)`: if that
   succeeds, the recorded brightness is 0; if it fails, the LED is marked
   faulted, its recorded brightness is unknown, and every snapshot says so
   (`brightness: null`, `fault: true`). Either way one `Changed` carries the
   result and the first error is returned. The partial states below use the
   same rule.

   **While faulted.** There is no previous brightness to restore, so every
   rollback that would reapply it applies the unknown-output rule instead
   (a forced off, then 0 recorded or the fault kept), with its one `Changed`.
   Only an operation that itself sets the output clears the fault, when it
   succeeds, and its own one `Changed` reports the cleared state: a manual
   brightness, entering default-on, a pattern, or the rule's forced off. A
   trigger change to none, timer or heartbeat and a blink change set no
   output and leave the fault; no worker step and no internal rollback
   clears it, so a cleared fault is always reported. While faulted the
   `Brightness` property reads null.
   `led_set_brightness()`, for kernel callers, becomes the same operation as
   `led_set_brightness_manual()`: it stops a timer, heartbeat or pattern
   trigger and sets the trigger to none on success, exactly as a manual
   brightness does, and its failures take the manual rules above. (Today it
   leaves a blinking worker running, which then overwrites the value at its
   next step, so a kernel caller could never hold a brightness while
   blinking; no in-tree caller depends on that.) The blink worker and
   `led_set_trigger(default-on)` use the internal setter instead (2.5).

   **A worker that will not restart.** Wherever a rollback or a delay change
   restarts a timer or heartbeat worker (a failed manual or kernel
   brightness from a blinking LED, a failed trigger change from one, a `Blink`
   change while `timer` runs) and the restart fails, the LED is not left
   selecting a trigger whose worker is stopped: the trigger becomes none, the
   unknown-output rule applies, one `Changed` reports the result, and the
   operation returns the restart's error (or the first error, if one came
   before it). For `Blink` the new delays are kept.

   **A worker step that fails.** A running timer or heartbeat worker whose
   step cannot set the output stops requeuing itself. So that the LED does
   not keep selecting a trigger whose worker has stopped, the failing step
   queues a separate recovery work item and returns; the recovery, outside
   the blink work, takes `led_trigger_lock`, checks that the same trigger
   generation (a counter every trigger change, and every worker restart,
   increments) is still selected and its worker stopped, and then sets the
   trigger to none and applies the unknown-output rule with its one
   `Changed`. The generation and trigger checked are the ones the failing
   step read when it queued the recovery, stored in the LED with it; any
   trigger change, `Blink` restart or other worker restart in between makes
   the recovery a no-op. The recovery cannot run inside the blink work
   itself: trigger changes cancel that work synchronously while holding
   `led_trigger_lock`.

   **The recovery's lifetime.** The LED has a `teardown` flag. The recovery
   does nothing once it is set, nor for an LED that is unregistered or
   unregistering, so a queued recovery never writes an LED that is going
   away. `led_device_unregister()` (2.6) sets the flag, then stops the blink
   worker and cancels the recovery synchronously, both before it takes
   `led_trigger_lock` (the recovery waits on that lock, so cancelling it
   while holding the lock could deadlock); with the flag set no trigger
   change can start a worker again and no step can queue a recovery. Only
   then does teardown take the locks, so neither work item can run once
   unregister returns, and the driver may free the LED.

   The same rule holds for the other two transitions, which today leave
   undefined states:
   - `led_set_trigger()`:
     - leaving an old pattern, a failed `pattern_clear` may have cleared part
       of the hardware: the trigger becomes none and the unknown-output rule
       applies, with its one `Changed`;
     - entering default-on from none or default-on, a failed brightness write
       is followed by reapplying the previous set brightness: if that
       succeeds, the old trigger stays, no `Changed`; if not, the
       unknown-output rule;
     - entering timer or heartbeat from none or default-on, a worker that
       will not start has changed no hardware: the old trigger stays, no
       `Changed`;
     - entering any trigger from timer or heartbeat that fails (a brightness
       write, a worker start): the old trigger is restored and its worker
       restarted, whose next step drives the output again; no `Changed`. If
       the old worker will not restart either, the output is whatever the
       last step left: the trigger becomes none and the unknown-output rule
       applies, with its one `Changed`;
     - from an old pattern already cleared, the unknown-output rule;
   - `led_set_pattern()`: a failed `pattern_set` may have overwritten part of
     the hardware (the LPG writes its LUT before it starts). From timer or
     heartbeat, the worker restarts; from none or default-on, the core calls
     `pattern_clear` and reapplies the set brightness; either succeeding means
     nothing changed and no `Changed`. From an old pattern, or when that
     restoration fails, the partial state applies, with its one `Changed`.

3. **A blink setter.** `led_set_blink(led, on_ms, off_ms)`, each 1 to 10000,
   stores both delays under `led_trigger_lock` and `led->lock`. When the
   trigger is `timer`, it restarts the worker at step 0, so the new delays
   apply at once; with any other trigger they are kept for a later `timer`.
   A restart that fails takes the rule for a worker that will not restart
   (2.2).
   Heartbeat timings are fixed and patterns carry their own. The worker reads
   both delays with atomic loads. A delay of 0 in the structure keeps meaning
   "the default" (500 ms) for drivers that never set one; reads report the
   effective value.

4. **Hardware patterns: encoding and per-LED limits.** Every in-tree
   `pattern_set` (qcom-lpg, qcom-qpnp-rgb) takes pairs: `{b, t}` then `{b, 0}`
   per step. `led.h` documents this as the core's pattern format. Limits are
   the device's, not the class's: `led_ops` gains an optional
   `pattern_limits(led, led_pattern_limits*)` filling
   - `max_steps` (0: patterns unsupported),
   - `min_interval_ms`, `max_interval_ms` for the interval, which is the
     second step's duration (with two steps, the last step's),
   - `uniform_intervals` (every such step must use the same interval),
   - `max_pause_intervals`: how many intervals the first and last steps may
     last, the device rounding them up to whole intervals.
   Every step's duration is at least 1 ms, the first and last included: the
   PWM core refuses a zero duration (`pwm_apply_pattern()`), so a zero pause
   is not a way to say "no pause".
   qcom-lpg fills it from the LUT it found (`max_steps` its LUT size, 0 without
   a LUT or on a channel subtype it cannot pattern), intervals 1 to 511 ms,
   uniform, pauses up to 255 intervals; qcom-qpnp-rgb from its own rules. An
   LED without `pattern_limits` or with `max_steps` 0 reports patterns as
   unsupported, and `pattern_set` is not called. The bus checks a request
   against the limits first; the driver keeps the last word, so a LUT another
   channel holds still gives `ENOSPC`. There is no software fallback.

5. **Change notification: one consistent snapshot per operation.** The
   snapshot is the set state: the trigger; the brightness last set by a caller
   (not the output a blink worker is toggling); the blink delays; and, while
   the trigger is pattern, the pattern itself: its steps, its repeat and a
   `pattern_generation` that every successful `led_set_pattern()` increments,
   so one pattern replacing another is visible. Each public operation that
   changes it sends exactly one `Changed`: `led_set_brightness()`,
   `led_set_brightness_manual()`, `led_set_trigger()`, `led_set_pattern()`,
   `led_set_blink()`, and registration with a default trigger. Ordering and
   consistency: every one of these takes `led_trigger_lock` (kernel
   `led_set_brightness()` too, which today does not), so state changes are
   totally ordered; at its end, still holding `led_trigger_lock`, the
   operation copies the snapshot under `led->lock`, assigns the next
   `sequence`, and sends it, then releases `led_trigger_lock`. Sends are
   therefore in `sequence` order, each describes the state its own operation
   left, and none repeats another's. A channel send does not block on
   readers. Nested calls send nothing of their own:
   `led_set_trigger(default-on)` sets the brightness through the internal
   setter and sends one snapshot. The blink worker drives the output through
   an internal setter that takes neither `led_trigger_lock` nor changes the
   set brightness, so blink steps send nothing. A failed operation sends
   nothing, except the partial states of 2.2.

6. **Publication hooks.** `led_device_register()` publishes the object after
   the LED is registered. `led_device_unregister()`, in this order, withdraws
   the object (3.3), sets the `teardown` flag, stops the blink worker and
   cancels a pending recovery synchronously (2.2), all before it takes
   `led_trigger_lock` or `led->lock`, so a handler
   holding a reference while it waits for those locks finishes before
   withdrawal waits on it; then the hardware teardown runs. Teardown stops
   the worker before clearing a pattern and turning the LED off, so a failure
   there leaves a defined state, not a stopped blinker still called timer:
   the trigger becomes none, the unknown-output rule applies (with a pattern
   clear that failed counting as a failed write), the LED stays registered,
   the object is published again, and then one `Changed` describes that
   state. The unregister returns the error, clearing the `teardown` flag so
   the LED works again; a later one tries again.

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
| `Info` | property, 0444 | `name`; `max_brightness`; from the LED's own node, each only when present: `color` (the LED binding's number), `function` (string), `label`; `triggers`: none, default-on, timer, heartbeat, and pattern only when the LED has a default pattern; `pattern`: the LED's limits (2.4), or `{max_steps: 0}` when unsupported |
| `Brightness` | property, 0644, reviewed | the set brightness, 0 to `max_brightness`, or null while faulted (2.2); a write is `led_set_brightness_manual()` |
| `Trigger` | property, 0644, reviewed | one of `Info.triggers`; others `EINVAL`, pattern without a default `ENOTSUP` |
| `Blink` | property, 0644, reviewed | `{delay_on_ms, delay_off_ms}`, effective values; a write is `led_set_blink()` |
| `Pattern` | method, 0700 | `{steps: [{brightness, delta_ms}], repeat}`: 2 to `max_steps` steps, each brightness at most `max_brightness`, every delta at least 1 ms; the interval (the second step's delta) within the LED's range, the inner deltas equal to it when the LED says so, the first and last deltas within its pause bound; repeat 1 (once) or -1 (forever); written as pairs (2.4) to `led_set_pattern()`; `ENOTSUP` without support, the driver's error (such as `ENOSPC`) otherwise |
| `Changed` | channel, 0444 | the snapshot of 2.5 per change: `sequence`, `monotonic_ns`, `brightness` (null while faulted), `fault`, `trigger`, `delay_on_ms`, `delay_off_ms`, and with the pattern trigger `pattern: {generation, steps, repeat}` |

Writers are root only (0644 properties, the 0700 method: the bus grants
methods to uid 0 or a mode with the execute bit). Letting apps light LEDs is
a user-space service's job; the kernel does not grant 0666 as the vendor OS
does. Flash LEDs' strobe and current are not exposed.

### 3.3 Lifetime

The object follows the backlight's protocol and order
(`kernel/drivers/interaction/display/backlight/ipcbus.c`): a reference count
starting at 1, a `removed` flag and a wait queue. Every handler and every
`Changed` send takes a reference, refuses with `ENODEV` once `removed` is set,
and drops it when done. Withdrawal, in this order: detach the object from the
LED, set `removed`, remove it from the collection, wait until only its own
reference remains, and only then destroy its members (properties, method,
channel) and free it. A handler or `Changed` send in flight therefore uses
live members and finishes before they go, and withdrawal runs before the LED
locks are taken (2.6).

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
- `Pattern`, on a fixture with limits (4 steps, intervals 1 to 511 ms,
  uniform, pauses up to 255 intervals): 2 and 4 steps reach `pattern_set` as
  pairs, a two-step pattern's interval being its second delta; 1 or 5 steps,
  a zero delta anywhere (first and last included), unequal inner deltas, a
  512 ms interval, a pause over 255 intervals, a brightness over the maximum
  and repeat 2 are refused; an
  LED without `pattern_limits` gives `ENOTSUP` and `Info.pattern.max_steps` 0;
  the driver's `ENOSPC` reaches the caller; the real qcom-lpg limits are
  checked through the existing `pmic-led` fixture (its LUT size, its subtype
  without a LUT giving 0);
- `Changed`: the payload's fields and an increasing `sequence`; one snapshot
  per accepted write and per kernel `led_set_trigger()`; one, not two, for
  default-on; none per blink step, and the snapshot's brightness unchanged
  while blinking; none for a failed write; a pattern replaced by another
  pattern gives a snapshot with the new steps and a higher generation;
  two threads writing different values concurrently, many times, give
  snapshots whose sequences are consecutive and whose last one matches the
  final state, with no state reported twice;
- failures, each with the snapshot asserted after it: manual brightness from
  `timer` (trigger restored, blinking resumed, no `Changed`) and from
  `pattern` (partial state, one `Changed`); a fixture setter that writes
  part of a value and then fails, from none: the previous brightness
  reapplied (no `Changed`), and when the reapply fails too, 0 recorded
  after a successful forced off, or the faulted state
  (`brightness: null`, `fault: true`) when that fails too, each with one
  `Changed`, and a later successful write clearing the fault; a stale
  `get_brightness` never consulted;
- the fault's lifetime: while faulted, a failing manual brightness, a
  failing default-on and a failing pattern each apply the unknown-output rule
  (one `Changed`); `Trigger none`, `Trigger timer` and a `Blink` write
  succeed and leave the fault, `Brightness` still reading null; a successful
  manual brightness, default-on or pattern clears it with one `Changed`; no
  blink step clears it;
- kernel `led_set_brightness()`: while faulted, a success clears the fault
  with one `Changed`; a failure from none reapplies the previous brightness,
  and while faulted takes the unknown-output rule;
- kernel `led_set_brightness()` from `timer` and from `heartbeat`: success
  stops the blinking, trigger none, the value held, one `Changed`; failure
  takes the manual rules (worker restarted, no `Changed`; or, when the
  restart fails, the unknown-output rule);
- refusals: a manual and a kernel brightness on a strobing flash LED that
  is blinking with `timer` or `heartbeat` are refused before the worker
  stops (trigger kept, blinking, no `Changed`); the same on a blinking LED
  being unregistered (`ENODEV`, trigger kept, no `Changed`), and, when the
  unregister begins between the stop and the second check, the worker
  restarted as for a strobe; a strobe started between the
  stop and the second check restarts the worker (no `Changed`), and when the
  restart fails too, the rule for a worker that will not restart;
- the recovery's lifetime: an unregister while a recovery is queued, and
  while one waits on `led_trigger_lock`, returns only after it is cancelled
  or has finished, with no `Changed` sent on the withdrawn object and no
  write to the LED; a `Blink` restart between the failed step and its
  recovery makes the recovery a no-op;
- a worker step that fails, for `timer` and for `heartbeat`: trigger none,
  the unknown-output rule, one `Changed` from the recovery; a trigger change
  racing the recovery leaves the new trigger alone;
- a failed `Pattern` from `timer` or `heartbeat`: the worker restarts (no
  `Changed`), and when it will not, the unknown-output rule with one
  `Changed`;
- restarts that fail: a failed manual brightness from `timer` whose worker
  will not restart, and a `Blink` change while `timer` runs whose restart
  fails, each end with trigger none, the unknown-output rule, one `Changed`
  and the restart's error, the new delays kept for `Blink`;
- worker starts, for each old trigger class: `Trigger timer` from none and
  from default-on whose worker will not start (old trigger and output kept,
  no `Changed`); `Trigger heartbeat` from timer whose
  start fails and whose old worker restarts (timer kept, blinking, no
  `Changed`), and whose old worker will not restart either (unknown-output
  rule, one `Changed`); default-on from an old pattern cleared before its
  brightness fails (unknown-output rule);
- failed trigger changes: a `pattern_clear` failing while leaving a pattern
  (unknown-output rule, one `Changed`); default-on from none whose write
  fails then reapplies (old trigger kept, no `Changed`), and whose reapply
  fails too (unknown-output rule); `Trigger default-on` from `timer` whose
  brightness fails (old trigger restored, no `Changed`); a `Pattern` whose
  `pattern_set` fails from none (pattern cleared, brightness reapplied, no
  `Changed`), from `timer` (blinking resumed) and from another pattern
  (partial state, one `Changed`);
- lifetime: an unregister while a `Pattern` call is held in the fixture's
  `pattern_set` waits for it, and its members stay valid until it returns; a
  `Changed` send held in flight during unregister completes before the
  channel is destroyed; a failing `pattern_clear` at unregister of a blinking
  or patterned LED leaves it registered, trigger none, output per the
  unknown-output rule, its object republished, and exactly one `Changed`
  after the republish; a second unregister then succeeds.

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

## Appendix B. Review of revision 2 (DeepSeek V4 Flash and GPT-6 Luna)

Both reviews passed revision 1's findings 1, 2, 4 and 8, and failed 3, 5, 6,
7 and 9 with the same five must-fix items.

| # | Finding | Answer |
|---|---|---|
| 1 | Members destroyed before references drain; unregister may deadlock | The backlight's order: detach, mark, remove, drain, then destroy; withdrawal before the LED locks (2.6, 3.3); tested with a held `Pattern` and a held `Changed` |
| 2 | Manual brightness not failure-atomic; clear outside `led->lock` | Clear and apply under `led->lock`; rollback from timer and heartbeat; a defined partial state from pattern with one snapshot (2.2); tested |
| 3 | Pattern limits overstate qcom-lpg | Per-LED `pattern_limits` op filled by each driver; qcom-lpg's LUT size, 1 to 511 ms uniform intervals, 255-interval pauses, 0 without a LUT; the driver keeps the last word (2.4, 3.2); tested on a fixture and the real LPG fixture |
| 4 | `Changed` event boundary | The set state is the snapshot; one event per public operation, none from nested calls or worker steps, which drive the output through an internal setter (2.5) |
| 5 | Tests miss payload, ordering, coalescing, teardown and failures | Added (4) |

## Appendix C. Review of revision 3 (DeepSeek V4 Flash)

| # | Finding | Answer |
|---|---|---|
| 1 | `Changed` not a complete, operation-consistent snapshot | The pattern (steps, repeat, generation) joins the snapshot; every state-changing operation takes `led_trigger_lock`, under which the snapshot is copied, numbered and sent (2.5, 3.2) |
| 2 | Failed `Trigger` and `Pattern` transitions | Rollback where the old state survives, the defined partial state where it does not, each with its exact event (2.2) |
| 3 | Tests miss the remaining state contract | Pattern replacement, concurrent ordering and every failure with its snapshot (4) |

## Appendix D. Review of revision 3 (GPT-6 Luna)

| # | Finding | Answer |
|---|---|---|
| 1 | A failed manual brightness is not atomic in hardware | No failed write is assumed harmless: the trigger's worker drives the output again, or the previous brightness is reapplied, or the output is read back or forced off and reported (2.2); tested with a partly writing setter |
| 2 | Pattern limits: zero pauses, the two-step interval | Every delta at least 1 ms, pauses included; the interval is the second step's delta, the last one for two steps (2.4, 3.2); tested |
| 3 | `Changed` not a lock-consistent complete snapshot | As appendix C 1: the pattern joins the snapshot, captured, numbered and sent under `led_trigger_lock` (2.5) |
| 4 | Failed `Trigger` and `Pattern` transitions | As appendix C 2 (2.2) |
| 5 | Tests | Partial setter failure, zero and two-step bounds, pattern replacement, concurrent ordering and failed transitions (4) |

## Appendix E. Review of revision 5 (DeepSeek V4 Flash and GPT-6 Luna)

Both reviews raised the same three findings.

| # | Finding | Answer |
|---|---|---|
| 1 | Failed `led_set_trigger()` states: a failing `pattern_clear`, default-on from none | Each case defined, with rollback where the output can be restored and the unknown-output rule otherwise (2.2); tested |
| 2 | Read-back is not total, and qcom-lpg's getter is cached | The core never reads back: one forced off, recorded 0, or a faulted state with `brightness: null` and `fault: true` until a write succeeds (2.2); tested, including that a stale getter is not used |
| 3 | Failed unregister and republish | Trigger none, the unknown-output rule, republish, then one `Changed`; a later unregister retries (2.6); tested by state, not only by path |

## Appendix F. Review of revision 6 (DeepSeek V4 Flash and GPT-6 Luna)

Both reviews raised the same two findings.

| # | Finding | Answer |
|---|---|---|
| 1 | The faulted state's lifetime | While faulted, rollbacks take the unknown-output rule; only an operation that sets the output clears the fault, with its own event; `Brightness` reads null (2.2, 3.2); tested |
| 2 | The worker-start matrix | A start that fails from none or default-on keeps the old trigger; a failed restart of the old worker takes the unknown-output rule (2.2); tested |

## Appendix G. Review of revision 7 (DeepSeek V4 Flash and GPT-6 Luna)

Both reviews raised the same two findings.

| # | Finding | Answer |
|---|---|---|
| 1 | Kernel `led_set_brightness()` in the fault contract | It sets the output: success clears a fault with one `Changed`; failure is a failed manual brightness (2.2); tested |
| 2 | Worker restarts that fail | One rule for every restart: trigger none, the unknown-output rule, one `Changed`, the error returned (2.2, 2.3); tested for a manual brightness rollback and a `Blink` change |

## Appendix H. Review of revision 8 (DeepSeek V4 Flash)

| # | Finding | Answer |
|---|---|---|
| 1 | Kernel `led_set_brightness()` from timer or heartbeat | It becomes the manual operation: success stops the trigger, failure takes the manual rules (2.2); tested from both |
| 2 | A worker step that fails after a successful restart | A recovery work item, outside the blink work, ends a stopped worker's trigger with the unknown-output rule and one event, unless the trigger changed meanwhile (2.2); tested, with a failed pattern from a blinking LED |

## Appendix I. Review of revision 9 (DeepSeek V4 Flash and GPT-6 Luna)

Flash raised two findings; Luna's one is Flash's second.

| # | Finding | Answer |
|---|---|---|
| 1 | A refusal after the worker stop leaves a stopped trigger (Flash) | Refusals are checked before the stop; one after it restores the worker, or takes the rule for a worker that will not restart (2.2); tested with a strobing flash LED (`EBUSY`) and an LED being unregistered (`ENODEV`) |
| 2 | The recovery's lifetime, generation and stopped-state contract (Flash 2, Luna 1) | The generation and trigger are the failing step's own; a `teardown` flag, set by unregister before it stops the worker and cancels the recovery, both outside `led_trigger_lock`, keeps a queued recovery from touching a departing LED (2.2, 2.6); tested with a queued and a waiting recovery, and a `Blink` restart in between |

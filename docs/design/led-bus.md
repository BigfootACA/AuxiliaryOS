# LEDs on the bus

Design date: 2026-12-01. Source baseline: `ac527f30c` (`feat/qcs7790-smp2p`).
Status: revision 1, for review by two non-author model families. Nothing is
implemented.

## 1. Problem

AuxOS has an LED class (`include/kernel/interaction/led.h`,
`kernel/drivers/interaction/leds/core.c`): drivers register `led_device`s,
and the kernel can set brightness, a software trigger (none, default-on,
timer, heartbeat, pattern) and hardware patterns. Nothing outside the kernel
can reach it: there is no bus object and no sysfs file, so no user, service or
app can light an LED.

The handheld that motivates this has an RGB indicator on its PMIC's light
pulse generator, three `led@1..3` children of the LPG with `color` 1, 2, 3
(red, green, blue) and labels `red`, `green`, `blue`; the `qcom-lpg` driver
already registers them. Its vendor OS exposes them to apps as
`/sys/class/leds/{red,green,blue}/brightness`, mode 0666, with no kernel
policy.

What the LEDs should show by default (charging, notifications) is a policy
for user space and is not decided here.

## 2. Decisions

1. Every registered `led_device` gets a bus object
   `/kernel/led/<name>`, the name escaped as `kobject_bus_path()` does, made
   on registration and destroyed before the device finishes unregistering.
2. The object follows the backlight's shape
   (`kernel/drivers/interaction/display/backlight/ipcbus.c`):
   - `Info` (read-only, 0444): name, `max_brightness`, `color` and `function`
     from the device's DT node when present (the LED common binding's numbers
     and strings), and the triggers the core offers;
   - `Brightness` (0644, reviewed): 0..`max_brightness`; a write sets the
     trigger to none first, as Linux does;
   - `Trigger` (0644, reviewed): one of the core's names; `timer` takes its
     delays from `Blink`;
   - `Blink` (0644, reviewed): `delay_on_ms`, `delay_off_ms`, each 1..10000;
   - `Pattern` (method, 0600): a list of up to 32 `{brightness, delta_ms}`
     steps and a repeat count, passed to `led_set_pattern()`;
   - `Changed` (channel, 0444): the name of the property that changed.
3. Writers: root only, as for the backlight. Letting apps light LEDs is a
   user-space service's job (it can mediate, rate-limit and arbitrate); the
   kernel does not grant 0666 as the vendor OS does.
4. Concurrency: every write takes the device's lock through the existing
   core calls; reads return the core's current values.
5. Flash LEDs (`flash_ops`) are out of scope: no object exposes strobe or
   flash current.

## 3. Tests (QEMU, generic code)

A fixture `led_device` with recording ops:

- the object appears on register and disappears on unregister, with `Info`
  from the fixture node's `color` and `function`;
- `Brightness` within range reaches `set_brightness` and clears a trigger;
  out of range is refused;
- each trigger name is accepted, an unknown one refused; `timer` blinks with
  the `Blink` delays;
- `Pattern` reaches `pattern_set` with the steps; 33 steps or a zero delta
  are refused;
- a non-root writer is refused;
- `Changed` fires once per accepted write.

## 4. On the device

One RAM boot: `/kernel/led/red`, `green`, `blue` exist; `Brightness` 255 on
each lights that colour (seen by a person, or confirmed by the LPG's
registers read back through the driver), 0 turns it off; `Trigger heartbeat`
blinks.

## 5. Open

- The default behaviour (charging, low battery, notifications), for the user
  to choose, in a user-space service.
- Whether apps get a mediated way to set colours.

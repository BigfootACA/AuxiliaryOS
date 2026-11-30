# A vendor PWM fan binding in pwm-fan

Design date: 2026-12-01. Source baseline: `ac527f30c` (`feat/qcs7790-smp2p`).
Status: revision 7, for review by two non-author model families. Revision 6
(`43b0b7922`) and its implementation were reviewed by DeepSeek V4 Flash and
GPT-6 Luna, who raised the same four findings; appendix E answers them. Revision 4
(`89404605d`) and its implementation were reviewed by DeepSeek V4 Flash and
GPT-6 Luna; appendix C answers Flash's findings and appendix D Luna's.
Revision 5 (`76bd9615a`) answered Flash's before Luna's arrived. Revision 2
(`7e38ff186`) was reviewed by DeepSeek V4 Flash and GPT-6 Luna; appendix A
answers Flash's nine findings and appendix B Luna's. Revision 3 (`7d03ede18`)
answered Flash's before Luna's arrived; revision 4 adds sleep, PWM polarity
and the period's source. Revision 3 also uses facts
measured on the handheld (section 1.2). An implementation of revision 2
exists on `fix/vendor-pwm-fan` and is reworked to this revision before review.

## 1. Problem

### 1.1 The binding

Some vendor trees describe a cooling fan with their own binding instead of
Linux's `pwm-fan`:

```dts
fan_controller {
	compatible = "gpio5-pwm";
	pwms = <&pmic_lpg 3 40000>;           /* channel, period in ns */
	gpio5-pwm-state = <0>;                 /* the vendor OS's own start state */
	gpio5-pwm-duty-ns = <10000>;           /* duty used when switched on */
	gpio5-pwm-period-ns = <40000>;
	qcom,fan-en-gpio = <&tlmm 55 0>;       /* fan power switch */
	qcom,fan-fg-gpio = <&tlmm 3 0x2004>;   /* tachometer (frequency generator) */
	pinctrl-names = "default", "sleep";
	pinctrl-0 = <&pwm_out &fan_en &fan_fg>;
	pinctrl-1 = <&pwm_out_sleep &fan_en_sleep &fan_fg_sleep>;
};
```

The vendor system drives it from user space through its own module; no
thermal zone references it. AuxOS has a `pwm-fan` driver with a cooling device
and a tachometer counter, but it matches only `pwm-fan`, publishes no RPM, and
the handheld's configuration does not build it.

### 1.2 Facts measured on the handheld

A fact-finding RAM boot of the revision 2 implementation
(`agents/qcs7790/boot-975ab25cd/v4/fan.txt`, 2026-12-01):

- the node binds, with three levels and the tachometer, in 105 ms;
- level 0: 0 RPM; the vendor duty (PWM value 64 of 255): 2790 RPM; full
  (255): 8970 RPM, counting falling edges at two per revolution;
- the switch line's flags are 0 (active high): the fan stops with it low;
- SoC and PMIC temperatures stayed within 45 to 47 C throughout.

Nothing in the vendor tree or the measurements shows the fan to be required
for the SoC's protection; the SoC has its own limits (LMH, BCL, thermal
throttling). It is treated as required anyway (decision 3), because a fan the
system cannot be shown to need is still cheaper to run than to miss.

## 2. Decisions

1. `pwm-fan` also matches `gpio5-pwm` and reads the vendor properties into its
   own model. One driver keeps one fan model, cooling device, tachometer and
   reboot path.

2. **The switch is required.** A four-wire fan may run at full speed when its
   PWM input is low or floating, so for this binding off must mean unpowered.
   `qcom,fan-en-gpio` is claimed (`gpiod_request()`, not only looked up: a
   line another consumer holds is not the fan's to drive), with its DT flags,
   and driven as a logical on/off; a line whose claim fails is dropped at
   once, so no unwind path ever drives another consumer's line, (`gpiod_direction_output(desc,false)`, then `gpiod_set_value()`), so
   an active-low line works. Absent: the probe fails with `EINVAL` and an
   error naming the property. Declared but failing to resolve or configure:
   the probe returns that error, `EPROBE_DEFER` included. Only the tachometer
   may be absent.

3. **A safe default until something owns the fan.** The fan starts at the
   vendor level (its duty, section 2.4) whatever `gpio5-pwm-state` says: the
   vendor OS starts it off because its own user space takes over at once, and
   nothing in AuxOS does. It stays there until a vote changes it (decision 8).
   A failed probe leaves the switch low (the pinctrl default state drives it
   low too), so the fan is off and the kernel log says why.

4. **Values fail closed.** Each violation fails the probe with `EINVAL` and an
   error naming the property:
   - the `pwms` specifier gives the period, as the PWM provider's parser
     reads it (the LPG's standard parser takes the second cell and rejects
     0); a specifier without one, or a zero period, fails the probe, with no
     fallback to `gpio5-pwm-period-ns`, which when present must equal it;
   - the specifier's polarity flag is kept: the PWM core carries it into the
     applied state, duties are logical, and a provider that cannot invert
     fails the first apply, which takes the error path of decision 5;
   - every `gpio5-pwm-*` value present must be exactly one cell; a present
     but malformed value fails like a wrong one, it is never taken as absent;
   - `gpio5-pwm-duty-ns` is required, with 0 < duty < period;
   - `gpio5-pwm-state`, when present, must be 0 or 1 (it is validated though
     not followed, decision 3);
   - levels without `cooling-levels`: 0, the vendor level
     `round(duty * 255 / period)` clamped to 1..254, and 255; with
     `cooling-levels`: strictly increasing, starting at 0, at most 255, and at
     least two levels, one of them equal to the vendor level. The vendor level
     is computed in 64 bits (duty and period are 32-bit values), so it cannot
     overflow.
   - the initial level (decision 3) is always the vendor level: its index
     among the levels, given or computed;
   - `pwm-fan`'s own optional values (`pulses-per-revolution`,
     `fan-stop-to-start-percent`, `fan-stop-to-start-us`,
     `fan-shutdown-percent`) likewise fail the probe when present but not one
     valid cell, for either binding.

5. **Order of every change.** No step may pass the fan a full-speed input
   while powered:
   - rising from 0: program the PWM's duty (enabled) while the switch is off,
     then turn the switch on;
   - between two levels above 0: change the duty only;
   - falling to 0: turn the switch off first, then disable the PWM;
   - a switch, or a `fan` supply, that will not cut: the error is returned at
     once, the PWM is left driving the fan at its current duty (taking it away
     from a powered four-wire fan could select full speed), and the recorded
     level stays what the fan is running at. The level is 0 only when the fan
     is known not to turn: its switch off, else its supply off, else (with
     neither) its PWM stopped;
   - a PWM error after the cut on a fall to 0, or a supply that will not cut
     after the switch did: the fan is unpowered, the error is returned, the
     level is 0, and the fan is recorded stopped so the next rise powers it
     again;
   - any other PWM or GPIO error on a change, and remove or a failed probe:
     switch off, then PWM off, then the recorded level is 0 and the error is
     returned;
   - sleep: AuxOS has no device suspend for this driver class today, so the
     vendor `sleep` pinctrl state is never applied and the fan keeps its level
     while the system runs. A future suspend callback must take the falling
     order, then apply the `sleep` state; resume must apply `default`, then
     restore the level in the rising order. Until then, nothing changes the
     pins but the driver;
   - reboot: the notifier marks the fan as shutting down, then turns every
     switch off without taking the fan's lock (one GPIO write, atomic with
     respect to the driver's other writes, which only ever happen under the
     lock and in the orders above), whatever `fan-shutdown-percent` says: that
     property keeps a fan without a switch turning, as in Linux, and is not
     applied to a switched fan; when applying it fails, that fan is turned
     off instead. It then takes the lock with a 500 ms bound to
     disable the PWM; on a timeout it turns the switch off again, because a
     change already past its check may have raised it. Powering on checks the
     shutting-down mark right before the switch write and refuses with
     `ECANCELED` after it, so nothing powers the fan once the notifier ran.

6. **Tachometer.** `qcom,fan-fg-gpio` is claimed as an input with flags 0:
   the vendor's flags cell is not a Linux GPIO flag set (bias is the pinctrl
   state's job), so it is ignored. Its interrupt counts falling edges only;
   `pulses-per-revolution` (default 2) is pulses, one falling edge each.
   - RPM is computed per window of about 1 s, as the driver does today, and
     stored atomically.
   - Stall: at a level above 0, three windows in a row with no pulse log one
     warning per episode and make the RPM read report `EIO` until pulses
     return.
   - Storm: a window with more than 4000 edges (120000 RPM at two per
     revolution) disables the interrupt, logs once, and makes the RPM read
     report `EIO` until the next probe.
   - At level 0 the RPM read reports 0, before any stall or storm state.
   - A vendor node without `qcom,fan-fg-gpio` has no tachometer: the generic
     binding's `interrupts` fallback is not taken for it.
   - Every runtime field (worker stop, stall and storm state, counts, the
     shutting-down mark, the switch state) is reset at probe, so a device
     removed and probed again starts afresh.

7. **Readings through hwmon.** Every `pwm-fan` (either binding) registers a
   read-only hwmon device named after the fan device, after its cooling
   device and after the tachometer worker has started (a fan whose worker
   could not start has no tachometer and so no `fan1_input`), and unregisters
   it first on remove. Remove fails, freeing nothing, while the hwmon device
   or the cooling device cannot be unregistered (a reading in use gives
   `EBUSY`), and when the fan cannot be powered down (a switch or supply that
   will not cut, or a switchless, supplyless fan whose PWM will not stop); a
   later remove retries. A probe that fails after the fan runs and cannot
   power it down marks its unwind pending (`remove_pending`, as gpio-keys
   does), so the next remove finishes it rather than the resources and a
   running fan being left behind. A registration failure unwinds the
   probe. Channels, as this hwmon core names them
   (`<prefix><number>_input`):
   - `fan1_input`: RPM (`HWMON_SENSOR_FAN`, number 1), present only with a
     tachometer;
   - `pwm1_input`: the applied 0..255 value (`HWMON_SENSOR_PWM`, number 1).
   This is not Linux's writable `pwm1`; control stays with the cooling device.
   Both values are read without the fan's lock, from atomically stored copies.

8. **Control and the thermal writers.** The cooling device's state is set by
   the thermal core: the governor target of any zone that maps the fan, raised
   to the root-only `SetCooling` vote when one exists
   (`MAX(governor_target, policy_vote)`). The vote is therefore a floor under
   automatic control, and `SetCooling 0` releases it. On this handheld no zone
   maps the fan, so the vote alone sets the level, `SetCooling 0` turns the fan
   off at root's explicit request, and without a vote the fan stays at its
   probe default (decision 3). A zone or sensor that is absent or failing
   changes nothing: the governor skips a device it cannot map.

9. **Configuration.** The handheld's configuration (`configs/sm8750_defconfig`)
   enables `CONFIG_HWMON_PWM_FAN`, in a separate commit.

## 3. Probe for the vendor binding

Order: pinctrl default; PWM (`pwms`) and its period; properties (decision 4);
switch line, requested off (decision 2); tachometer line and its interrupt,
when declared (decision 6); initial level (decision 3, in the rising order of
decision 5); reboot notifier; cooling device; tachometer worker; hwmon
device. A failure at any
step unwinds in reverse and leaves the switch off and the PWM disabled.

## 4. Tests (QEMU, generic code)

A `pwm-fan` selftest with a fixture PWM chip and a fixture GPIO/interrupt
chip whose lines are writable and that record one ordered event log of PWM
applies and GPIO writes:

- probe: vendor level at start for `gpio5-pwm-state` 0 and 1; levels 0, 64,
  255 for duty 10000 of 40000;
- rising and falling order, from the event log: duty before switch on;
  switch off before PWM off;
- an active-low switch line is driven logically;
- a missing switch, an unresolvable switch, a zero or mismatched period,
  duty 0 or duty equal to the period, `gpio5-pwm-state` 2, and bad
  `cooling-levels` each fail the probe with the switch off;
- a PWM apply error and a GPIO error on a change leave the switch off, the
  PWM disabled and level 0;
- remove and the reboot notifier leave the switch off and the PWM disabled,
  the reboot path also with the fan's lock held elsewhere;
- a `pwms` specifier with the inverted flag reaches the PWM's applied state;
  a provider whose apply fails leaves the switch off;
- a `pwms` specifier without a period fails the probe;
- tachometer: a pulse train gives the expected RPM; three empty windows at a
  level above 0 give `EIO` and one warning; a storm disables the interrupt;
  without a tachometer there is no `fan1_input`;
- hwmon: `fan1_input` and `pwm1_input` exist with the right values and go
  away on remove;
- a `pwm-fan` node keeps its behaviour and gains the readings.

Reds on the commit before the change, or by mutation where that commit
cannot express the case.

## 5. On the device

One RAM boot of the merged tip with the read-only hook used for the facts
(`agents/qcs7790/post-ready-fan.sh`): the fan at the vendor level from boot
(2790 RPM range), `SetCooling` 2 and 0 change it, the temperatures of the SoC
and PMIC zones logged at every step with the same stop rules, and the vote
released (`SetCooling 0` then left at the default by a reboot) at the end.

## 6. Open: automatic control

Decision 3 meets the safety need without a policy. A temperature policy (a
described cooling map or a user-space service) and its preference, quiet or
cool, are the user's choice and a later design.

## Appendix A. Review of revision 2 (DeepSeek V4 Flash)

| # | Finding | Answer |
|---|---|---|
| 1 | Off by default with no cooling owner | The fan starts at the vendor level and stays there until a vote (decisions 3, 8); facts in 1.2 |
| 2 | A missing switch breaks the off guarantee | The switch is required; declared failures fail the probe, `EPROBE_DEFER` included (decision 2) |
| 3 | Ordering of changes, errors and reboot | Rising: duty, then switch; falling: switch, then PWM; every error path ends switch off, PWM off; reboot turns the switch off without the lock (decision 5) |
| 4 | GPIO flags ignored | The switch keeps its DT flags and is driven logically; the tachometer's vendor flags cell is ignored and its edge set explicitly (decisions 2, 6) |
| 5 | Numeric properties not fail-closed | Every value validated, each violation fails the probe (decision 4) |
| 6 | Tachometer units and health | Falling edges, pulses per revolution; stall and storm defined; `EIO` distinguishes them from a stopped fan; absent tachometer means no `fan1_input` (decision 6) |
| 7 | `pwm1` is not what hwmon exposes | The ABI is stated as this core makes it: `fan1_input`, `pwm1_input`; numbers, lookup name, locking and registration order defined (decision 7) |
| 8 | The QEMU plan cannot exercise the enable path | Writable fixture lines with an ordered event log; the failure, order and reboot cases listed (section 4) |
| 9 | `SetCooling` is not a single writer | The vote is a floor under any governor target, released by `SetCooling 0`; behaviour with no zone stated (decision 8) |

## Appendix B. Review of revision 2 (GPT-6 Luna)

| # | Finding | Answer |
|---|---|---|
| 1 | Cooling safety has no owner or fallback | Vendor level from probe until a vote; probe, vote and sensor-failure behaviour stated (decisions 3, 8; facts 1.2) |
| 2 | An optional switch cannot guarantee off | The switch is required; declared failures fail the probe (decision 2) |
| 3 | Transition and failure ordering, sleep and resume | Rising and falling orders, every error and unwind path, reboot without the lock; no suspend exists today, and a future one must take the falling order then the `sleep` state (decision 5) |
| 4 | GPIO and PWM polarity | The switch is driven logically with its DT flags; the tachometer's vendor flags cell is ignored; the PWM specifier's inverted flag is kept and an unsupported one fails safe (decisions 2, 4, 6) |
| 5 | Fail-closed validation, overflow, period source | Every value validated; 64-bit level arithmetic; the period comes only from the specifier as its provider parses it, with no fallback (decision 4) |
| 6 | Tachometer units and health | Falling edges, pulses per revolution; stall and storm reported as `EIO`; no tachometer, no `fan1_input` (decision 6) |
| 7 | hwmon ABI and lifetime | `fan1_input`, `pwm1_input` as this core names them, number 1; registered after the cooling device, unregistered first, unwound on failure; atomic copies for both values (decision 7) |
| 8 | `SetCooling` versus automatic policy | The vote is a floor, released by `SetCooling 0`; no zone maps the fan here; missing or failing zones change nothing (decision 8) |
| 9 | The fixture cannot test the enable path | Writable recording lines and an ordered event log; polarity, validation, rollback, reboot, tachometer and hwmon cases (section 4) |

## Appendix C. Review of revision 4 and its implementation (DeepSeek V4 Flash)

| # | Finding | Answer |
|---|---|---|
| 1 | A failed switch-off is reported as success, the PWM disabled | The switch error is returned and the PWM left driving the fan; the level is 0 only with the switch known off (decision 5); tested on a falling change |
| 2 | Vendor `cooling-levels` not fail-closed; a malformed period taken as absent | At least two levels; the initial level is the lowest at or above the vendor level; every `gpio5-pwm-*` value must be one cell (decision 4); tested |
| 3 | Reboot may leave the fan powered | Every switch is cut outside the lock and again after a lock timeout; `fan-shutdown-percent` is not applied to a switched fan; nothing powers the fan after the notifier (decision 5); tested with the lock held and a shutdown percentage |
| 4 | hwmon teardown and degraded registration | Remove fails whole while a reading is in use; hwmon registers after the tachometer worker (decision 7); tested with a held reading |
| 5 | A commit message over the length rule | Rewrapped when the series is restacked; no code change |

The evidence count is corrected: the red run of revision 4 shows 12 failures
before its timeout, not 14.

## Appendix D. Review of revision 4 and its implementation (GPT-6 Luna)

| # | Finding | Answer |
|---|---|---|
| 1 | The lines are never requested | Both are claimed with `gpiod_request()` and freed on teardown (decisions 2, 6); tested by the fixture's request and free counts |
| 2 | Levels may select an invalid or full-speed default | `cooling-levels` must hold the vendor level, and the fan starts there (decision 4); tested |
| 3 | Present malformed values do not fail closed | Every `gpio5-pwm-*` value and every optional `pwm-fan` value must be one valid cell when present (decision 4); tested |
| 4 | Reboot may leave the fan powered | As appendix C 3, and a failed shutdown level ends off (decision 5); tested |
| 5 | A vendor node without FG taken as tachometer | No generic `interrupts` fallback for the vendor binding (decision 6); tested with an unrelated interrupt |
| 6 | A failed switch-off reported as success | As appendix C 1 |
| 7 | Tachometer fault state and worker lifetime | Level 0 reads 0 first; every runtime field reset at probe; hwmon after the worker (decisions 6, 7); tested by a storm then stop, and a reprobe |
| 8 | Busy unregisters ignored | As appendix C 4 |
| 9 | A commit message over the limit | As appendix C 5 |

## Appendix E. Review of revision 6 and its implementation (DeepSeek V4 Flash and GPT-6 Luna)

Both reviews raised the same four findings.

| # | Finding | Answer |
|---|---|---|
| 1 | A failed PWM disable on the fall leaves the fan unable to restart | The fan is recorded stopped once its power is cut, so the next rise powers it (decision 5); tested |
| 2 | Cleanup discards a failed power-off | Remove fails and frees nothing while the fan cannot be powered down; a retry completes it (decision 7); tested for a switched and a switchless fan |
| 3 | A supply that will not cut is swallowed | Treated as a switch that will not cut; `supply_enabled` reset at probe (decisions 5, 6); tested with a fixture supply |
| 4 | Commits without the co-author trailer | Messages restacked with every required trailer; no code change |

## Appendix F. Review of revision 7 and its implementation (DeepSeek V4 Flash and GPT-6 Luna)

Flash raised finding 1; Luna raised it too, and findings 2 and 3.

| # | Finding | Answer |
|---|---|---|
| 1 | A switch-plus-supply fan cannot restart after a failed fall | A failed cut that still leaves the fan unpowered records it stopped, so the next rise powers it (decision 5); tested with a fan that has both |
| 2 | Probe unwind drives a switch line it does not own | A line whose claim fails is dropped at once (decision 2); tested with a line held elsewhere, never written |
| 3 | A zero period leaks the PWM claim | A PWM that never got a usable period was never driven: cleanup releases it without trying to stop it; tested on a channel never applied before, then claimed by another fan |

## Appendix G. A question raised with the review of revision 8 (GPT-6 Luna)

Both reviews of revision 8 raised no must-fix. Luna asked whether a failed
probe that cannot power the fan down strands its resources, since a failed
probe gets no remove. It can, when a later probe step and the power-down
both fail; the unwind is now left pending for the next remove (decision 7),
tested with a taken hwmon name and a PWM that will not stop.

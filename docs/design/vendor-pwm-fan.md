# A vendor PWM fan binding in pwm-fan

Design date: 2026-12-01. Source baseline: `ac527f30c` (`feat/qcs7790-smp2p`).
Status: revision 2, for review by two non-author model families. Revision 1
(`0921c9c17`) left the tachometer's RPM unreadable; revision 2 adds
decision 7. Nothing is implemented.

## 1. Problem

Some vendor trees describe a cooling fan with their own binding instead of
Linux's `pwm-fan`:

```dts
fan_controller {
	compatible = "gpio5-pwm";
	pwms = <&pmic_lpg 3 40000>;           /* channel, period in ns */
	gpio5-pwm-state = <0>;                 /* 0: off at boot */
	gpio5-pwm-duty-ns = <10000>;           /* duty used when switched on */
	gpio5-pwm-period-ns = <40000>;
	qcom,fan-en-gpio = <&tlmm 55 0>;       /* fan power enable, active high */
	qcom,fan-fg-gpio = <&tlmm 3 0x2004>;   /* tachometer (frequency generator) */
	pinctrl-names = "default", "sleep";
	pinctrl-0 = <&pwm_out &fan_en &fan_fg>;
	pinctrl-1 = <&pwm_out_sleep &fan_en_sleep &fan_fg_sleep>;
};
```

The vendor system drives it from user space through its own module
(`state`, `duty`, `speed` files); no thermal zone references it. AuxOS has a
`pwm-fan` driver with a cooling device and a tachometer, but it matches only
`pwm-fan`, so such a fan is never driven.

## 2. Decisions

1. `pwm-fan` also matches `gpio5-pwm` and reads the vendor properties into its
   own model. No new driver: the fan, cooling device, tachometer and reboot
   behaviour stay one implementation.
2. The enable GPIO is the fan's power switch: driven high while the cooling
   state is above 0, low at state 0, on remove and before reboot. This differs
   from the driver's optional `fan-supply`, which stays on at level 0: many
   four-wire fans run at full speed when their PWM input is low or floating,
   so with a switch present, off must mean unpowered.
3. Initial state follows the vendor property: `gpio5-pwm-state = <0>` (or
   absent) starts the fan off, unlike Linux `pwm-fan`, which starts at full
   speed and waits for a thermal zone to lower it. Nothing lowers it here, so
   starting at full speed would leave it there.
4. Cooling levels without `cooling-levels`: `0` and the vendor duty
   (`gpio5-pwm-duty-ns` over the period, scaled to 0..255), plus 255 when the
   vendor duty is below it: states off, vendor, full.
5. Tachometer: the `qcom,fan-fg-gpio` line, as a GPIO interrupt on both edges
   counted by the existing worker; `pulses-per-revolution` defaults to 2, as
   Linux.
6. Control: the existing cooling device object (`/kernel/thermal/cooling/*`,
   `SetCooling`, root only) and its `State`. Automatic control from
   temperature is a separate decision (section 6).
7. Readings: the driver computes RPM today but publishes it nowhere. Every
   `pwm-fan` (either binding) registers a hwmon device named after the fan
   device, with a `HWMON_SENSOR_FAN` channel (RPM, 0 without a tachometer
   or while stopped) and a `HWMON_SENSOR_PWM` channel (the applied 0 to 255
   value), as Linux's `fan1_input` and `pwm1`. Read-only: control stays the
   cooling device's, so there is one writer.

## 3. Probe for the vendor binding

Order: pinctrl default; PWM (`pwms`, period from its cell, or
`gpio5-pwm-period-ns` when the cell is absent); levels (decision 4); enable
GPIO requested low; tachometer GPIO and its interrupt; initial state
(decision 3); reboot notifier; cooling device. Failures unwind in reverse, as
the driver does today. A missing enable or tachometer GPIO is not fatal: the
fan runs without a switch or without RPM.

## 4. Tests (QEMU, generic code)

A new `pwm-fan` selftest: a fixture PWM chip registered with `pwmchip_add()`
that records each applied state, and fixture GPIOs as the lid-supply selftest
uses, on a fixture tree with one `gpio5-pwm` node and one `pwm-fan` node.

- the vendor binding probes with a fixture PWM and GPIOs; levels are
  0/64/255 for duty 10000 of 40000;
- initial state 0: PWM disabled, enable low; `gpio5-pwm-state = <1>`: vendor
  level, enable high;
- `SetCooling` to each state drives PWM duty and the enable GPIO;
- a tachometer pulse train, injected through the fixture interrupt domain,
  gives the expected RPM on the hwmon FAN channel; the PWM channel follows
  each state;
- remove and reboot leave PWM disabled and enable low;
- a `pwm-fan` node keeps today's behaviour (starts at the top level, no
  enable GPIO) and gains the same hwmon channels.

## 5. On the device

One RAM boot: the fan registers off; `SetCooling` 1 and 2 spin it with RPM
reported; 0 stops it. A person hears it, or RPM confirms it alone.

## 6. Open: automatic control

The vendor system leaves the fan to user space. Choices for AuxOS, for the
user:

- manual only (the vendor's behaviour);
- a kernel thermal zone policy from a described cooling map (needs a machine
  description row);
- a user-space service reading `/kernel/thermal/zone/*/Temperature`.

The hardware limits (LMH, BCL) protect the SoC either way.

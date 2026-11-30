# Lid switches in gpio-keys

AuxiliaryOS binds two descriptions of a lid switch to `gpio-keys`.

## A gpio-keys child of type EV_SW

The Linux binding, as it is: a child with `gpios`, `linux,code = <SW_LID>`
and `linux,input-type = <EV_SW>`. It is a switch, on at its GPIO's active
level, which the GPIO's flags state; it reports its state right after the
input device registers. Any `linux,input-type` other than EV_KEY or EV_SW
fails the probe.

## A downstream `qcom,hall-switch` node

The node itself is the one switch, `SW_LID`, read from `hall-gpio`
(`hall-gpios` also works). Its default pinctrl state is applied first.

Polarity, in order:

1. The GPIO's flags. With `GPIO_ACTIVE_LOW`, an active line, which is
   low, is a closed lid, and nothing else is applied.
2. Without an active-low flag, the binding's convention: the sensor pulls
   the line low while the lid's magnet is near, so a low line is a closed
   lid. This is how a downstream device tree with flags 0 reads.
3. `auxiliaryos,hall-active-high` (boolean, AuxiliaryOS's own property):
   for a sensor that drives the line high when the lid is closed, without
   an active-low flag. It is ignored when the flags say active-low.

## A powered downstream hall switch

- `vdd-supply` (optional): the sensor's supply, in the live DT or named by
  the machine description (docs/design/described-supplies.md). Without it the
  switch behaves as above.
- With it, probe sets the supply to 1.8 V to 1.9 V (the 1.8 V I/O level of the
  line the sensor drives) unless `auxiliaryos,vdd-microvolt = <min max>` says
  otherwise, enables it (an `EBUSY` is retried three times, 10 ms apart),
  waits 150 ms for the sensor's output to be valid, and only then reads the
  line and registers the `SW_LID` input device.
- A failure to power the sensor unwinds the probe and leaves no `SW_LID` input
  device, so an unpowered, clamped line is never read as a closed lid. The
  probe returns the error, not `EPROBE_DEFER`.
- The supply stays on while the switch is bound; remove turns it off after the
  worker, the interrupt and the input device are gone.

## Common properties

- `debounce-interval`: milliseconds; 0 is no debounce. Absent, 20 ms.
- `wakeup-source` (and the older `gpio-key,wakeup`): read and kept per
  key. AuxiliaryOS has no system suspend or IRQ wake yet; when it has,
  these keys arm their interrupt for wake and rescan on resume.

A key without an interrupt is polled every 10 ms. With an interrupt, the
driver scans once more right after the interrupts are enabled, so an edge
between its first scan and the enable is not lost.

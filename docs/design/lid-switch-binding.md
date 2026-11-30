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

## Common properties

- `debounce-interval`: milliseconds; 0 is no debounce. Absent, 20 ms.
- `wakeup-source` (and the older `gpio-key,wakeup`): read and kept per
  key. AuxiliaryOS has no system suspend or IRQ wake yet; when it has,
  these keys arm their interrupt for wake and rescan on resume.

A key without an interrupt is polled every 10 ms. With an interrupt, the
driver scans once more right after the interrupts are enabled, so an edge
between its first scan and the enable is not lost.

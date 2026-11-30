# Described supplies, and a powered hall switch

Design date: 2026-11-30. Source baseline: `2ea5cc788` (`feat/qcs7790-smp2p`).
Status: revision 1, for review by two non-author model families. Nothing is
implemented; the diagnostic branch `diag/lid-bias` is evidence only and is
never merged.

## 1. Problem

A downstream `qcom,hall-switch` node (docs/design/lid-switch-binding.md) names
its GPIO and pinctrl state but not the sensor's supply. On the handheld this
was found on, the sensor is powered by a rail that the sensor DSP (ADSP) votes
on under Android. AuxiliaryOS does not run that DSP, so the rail stays off, the
unpowered sensor's CMOS output clamps the line low, and the lid always reads
closed.

Evidence (RAM boots on the device, logs in `agents/qcs7790/boot-*/`):

| Run | What was done | Result |
|---|---|---|
| r2 | Person opened and closed the lid; `SW_LID` sampled every second | Always closed, no IRQ |
| r3 | Line read with bias none, pull-up, pull-down, 5 reads each | All 0: driven or clamped, not floating |
| r5 | Candidate rails recorded, nothing changed | L15B, L18B, L23B, L16B, LDOG2 off; L7B, L8B on |
| r6 | L23B, L18B, L15B each on at 1.8 V for 60 ms | Line stays 0 |
| r7 | L16B on at 2.9 V, then LDOG2 on at 1.8 V, 60 ms each | L16B: 0. **LDOG2: 1 1 1; back to 0 once off** |

The lid was open in r7 (Android reported `LID_OPEN` just before), and the
binding reads a high line as open, so the polarity was right all along. The
Android kernel module for this node (`hall_switch.ko`) reads the same way (raw
0 is closed) and also never takes a regulator: it relies on the DSP's vote.

The rail was found from the DSP firmware, whose PMIC clients are listed in the
order `pcie0, pcie1, sensor_vdd, sensor_vdd_2, sensor_vddio, sensor_vddio_2,
usb_hs0` and whose RPMh resources follow in the order `ldob2, ldob4, ldob16,
ldog2, ldob7, ldok7, ldob17`. LDOG2 is `sensor_vdd_2`. That mapping is only
inferred from the string order; r7 is what establishes it.

The reference design this board follows uses a ROHM BU52053NVX hall IC on a
1.8 V supply (Qualcomm reference schematics and sensor overview, looked up by
the main session; part `U7101`, `VDD` on a 1.8 V rail, output `HALL_INT_N`).
**The part on this handheld is not known**; the design uses the reference part's
datasheet and verifies the timing on the device (section 6).

## 2. Decisions

1. **A generic machine-description rule, "described supplies".** A
   `devices/<name>` entry may state, for the node it targets, a supply that the
   target's binding defines but the live DT leaves out. It names the regulator
   node by path. It is not specific to hall switches.
2. **No voltage in the description.** The description says which rail; the
   consumer's binding says what voltage the consumer needs; the regulator
   node's own DT range bounds it (section 4).
3. **The hall switch never touches its supply in probe.** Probe registers the
   input device and returns; the driver's existing worker powers the sensor,
   waits for valid output, then starts reporting (section 5). A slow or failed
   regulator call can never hold up boot (open item 23 in section 8).
4. **The supply stays on while the device is bound**, including any future
   system suspend, so the lid can wake the device.

## 3. Described supplies (machine description)

### 3.1 Format

```dts
devices {
	lid {
		match = "match-vendor";
		target-compatible = "qcom,hall-switch";
		vdd-supply-node = "/soc/rsc@17a00000/drv@2/rpmh-regulator-ldog2/vreg-pm_v6g-l2";
	};
};
```

- A property named `<supply>-supply-node` on a `devices/<name>` entry stands in
  for the `<supply>-supply` phandle the target's binding defines. It follows the
  existing rule for references to live nodes (machine-description.md §4.4): a
  path string named `*-node`, resolved against the live DT at activation. No
  phandle is added anywhere.
- The target is named by the usual rules (§4.1): `target-compatible` when the
  compatible is unique among candidates, as `qcom,hall-switch` is on this
  device; `target-path` otherwise.

### 3.2 Validation and resolution

At activation, for each `*-supply-node` property of a resolved entry:

- the `(target binding, supply name)` pair must be listed in the registry
  (section 3.4); otherwise the property is unregistered, reported at INFO and
  not served, as for any unregistered property;
- the path must name an enabled live node that carries `regulator-name`, so
  that it is a regulator node and not, say, the regulator's parent;
- it must not name the target itself;
- if the live target already has `<supply>-supply`, the described supply is
  **shadowed** (§7: the live DT wins) and listed as such in `Info`;
- two resolved entries stating the same supply for the same node reject that
  property for both (§4.2 step 5).

A failure of any of these is a resolution failure of that property only
(§4.3): other entries and sections still apply.

### 3.3 Consumer side: the regulator core

`lookup_supply_node()` in `kernel/drivers/power/regulator/core/core.c` already
resolves `<id>-supply` from the consumer's node. When the live node has no such
property (today `ENOENT`), it asks the description:

```c
/* New: the described supply for a live node, as a live of_node. */
int machine_description_supply(const of_node *target, const char *supply,
			       of_node *regulator);
```

- returns `0` and the cached live regulator node when a resolved, unshadowed
  `<supply>-supply-node` exists for that target;
- returns `ENOENT` otherwise, so every existing caller sees exactly today's
  behaviour, including `regulator_get_optional()` returning `ENODEV`.

From there the lookup is the one a DT phandle gets: `find_rdev_by_node_locked()`,
and `EPROBE_DEFER` with `device_defer_supplier()` while the regulator has not
registered. Consumers do not change: a driver calling
`regulator_get_optional(dev, "vdd")` gets the described supply with no
description-specific code.

### 3.4 Registry row (machine-description.md §8)

| Section / property | Owner | Units and semantics | Precedence | Kind | After runtime replacement |
|---|---|---|---|---|---|
| `devices/*` `<supply>-supply-node` | regulator core | Path of the live regulator node that the target binding's `<supply>-supply` would reference. Allowed pairs: `qcom,hall-switch` / `vdd` (docs/design/lid-switch-binding.md). | Live `<supply>-supply` > described supply; shadowed ones in `Info` | boot-only | ignored until the next boot, listed in `Info` |

Against the three tests of §2.2:

1. *A binding defines it for that class of node.* The hall-switch binding is
   AuxiliaryOS's own description of a downstream node (lid-switch-binding.md);
   this design adds `vdd-supply` to it (section 5.1), as Linux bindings for
   powered sensors do. Each new pair needs the same: the supply is in the
   target's binding before the row lists it.
2. *Its consumer is generic.* The regulator core and the gpio-keys driver,
   neither with a branch on machine identity.
3. *It records how the hardware is built.* Which rail feeds a sensor is wiring.

A voltage, a delay or an always-on flag is **not** a supply fact and is not
added (§2.2). Section 4 explains why none is needed.

`Info.entries` lists each described supply as `resolved`, `shadowed` or
`rejected` with its reason, like other properties.

## 4. Voltage

The description carries no number. The voltage comes from two places that
already exist:

1. **The consumer's binding states what the device needs.** For
   `qcom,hall-switch`, section 5.1 states the supply as the 1.8 V I/O level of
   the GPIO the sensor drives: the driver requests **1.8 V to 1.9 V**. The
   sensor's output is push-pull CMOS (`VOH = VDD - 0.2 V`, datasheet page 8), so
   its supply is the high level the GPIO sees, and Qualcomm TLMM GPIOs of this
   class are 1.8 V I/O. An optional binding property,
   `auxiliaryos,vdd-microvolt = <min max>`, overrides the range for a sensor
   wired otherwise; it belongs on the hall node and is not a description
   property.
2. **The regulator's DT range bounds it.** `regulator_set_voltage()` already
   refuses a request outside the regulator node's `regulator-min/max-microvolt`.
   LDOG2's range is 1.08 V to 2.0 V, so 1.8 V to 1.9 V fits.

Why not a microvolt value in the description: it would be the first voltage a
description carries, against §2.2, and it is not needed, because the needed
voltage is a property of the consumer (what its datasheet requires), not of
the machine. If a future board needs a hall sensor at another level, the
binding property above is where it goes; if the live node cannot carry it,
that would be a separate registry row, argued on its own.

Why a request and not just enabling the rail: in AuxiliaryOS this rail
registers at its `qcom,init-voltage` of 1.08 V (r5), below the sensor's
1.65 V minimum.

## 5. The hall switch with a supply (gpio-keys)

### 5.1 Binding addition (docs/design/lid-switch-binding.md)

- `vdd-supply` (optional): the sensor's supply. Requested at 1.8 V to 1.9 V
  unless `auxiliaryos,vdd-microvolt` says otherwise.
- Without `vdd-supply`, in the live DT or described, the switch behaves exactly
  as today.

### 5.2 Driver behaviour

In probe (no regulator call that can block):

1. `regulator_get_optional(dev, "vdd")`. `ENODEV`: no supply, today's path.
   `EPROBE_DEFER`: defer, as for any missing supplier (r5 showed the RPMh
   regulators are registered by the time gpio-keys probes, so this is not
   expected to repeat).
2. Request the GPIO and pinctrl as today, register the input device with
   `SW_LID` reported as **open** (0), and leave the line's interrupt
   **disabled**. Start the worker. Return.

In the worker, before its first scan:

1. `regulator_set_voltage(1.8 V, 1.9 V)`, then `regulator_enable()`.
2. Wait **150 ms**: the datasheet gives the period `Tp` as 50 ms typical,
   100 ms maximum, and states "After applying power supply, it takes one cycle
   of period (TP) to become definite output" (ROHM No.10045EGT02, 2011.12
   Rev.G, page 8, BU52053NVX table, note ※22; startup time 48 µs, page 22).
   150 ms is the maximum period plus half of it as margin.
3. Read the line, report the state, enable the interrupt, and rescan once
   after enabling, as today.

Failure handling:

- A regulator call that **returns an error**: log it with the error, keep
  `SW_LID` at open, keep the interrupt off, and retry the power-up after 1 s,
  then 2 s, 4 s, up to 30 s between tries, logging only when the error
  changes. The rest of the system never waits on it. Reporting "open" while
  the sensor is unpowered is the safe state: a lid-close policy (screen off)
  never triggers on a sensor that cannot be read.
- A regulator call that **never returns** (open item 23): only the worker task
  blocks. Boot, the input device and every other driver continue. `remove`
  marks the device `remove_pending` instead of waiting forever on the worker,
  through the existing `gpio_keys_cleanup()` path.
- The interrupt is never enabled on an unpowered line, so a clamped line cannot
  produce edges that look like lid events.

On remove: disable the interrupt, stop the worker, `regulator_disable()` and
put the regulator.

### 5.3 Suspend

AuxiliaryOS has no system suspend yet (lid-switch-binding.md). The design for
when it has one: a hall switch with `wakeup-source` keeps its supply on across
suspend, since its interrupt is the wake source; one without `wakeup-source`
may turn it off and repeat the 150 ms power-up and rescan on resume. The
handheld's node has no `wakeup-source`, but Android keeps the rail on and arms
the line for wake (`irq_set_irq_wake` in `hall_switch.ko`), so its description
of the lid as a wake source belongs to the future suspend design, not here.
Average current is 5 µA typical, 8 µA maximum (page 8), so keeping it on costs
nothing measurable.

## 6. Tests

QEMU selftests (written first, red on the pre-change commit or by mutation):

- **Description validation:** a `vdd-supply-node` entry resolves; an
  unregistered supply name is not served; a path to a node without
  `regulator-name` rejects the property; a target that already has
  `vdd-supply` shadows it; two entries for the same node reject the property.
- **Regulator core:** `regulator_get_optional(dev, "vdd")` on a node without
  `vdd-supply` returns the described regulator; without a description it still
  returns `ENODEV`; an unregistered regulator defers.
- **Hall switch with a fake regulator and a fake GPIO chip:**
  - probe returns without any regulator call;
  - the worker requests 1.8 V to 1.9 V, enables, and reads only after 150 ms;
  - `SW_LID` stays open and the IRQ stays off until then;
  - an `enable` error keeps it open with the IRQ off and retries with backoff;
  - a blocked `enable` does not block probe or other devices, and remove
    completes with `remove_pending`;
  - remove disables the supply;
  - no supply: today's behaviour unchanged (existing lid-switch suite).

On the device (RAM boot, after review and merge):

- the description resolves and `Info` lists `vdd-supply-node` resolved;
- after power-up, the line sampled every millisecond for 200 ms, to measure
  when the output settles and confirm the 150 ms wait;
- a person opens and closes the lid several times: `SW_LID` follows, the IRQ
  count rises;
- LDOG2's `State` shows one user while bound.

## 7. Files

- `docs/design/machine-description.md`: rule in §4.4, row in §8.
- `docs/design/lid-switch-binding.md`: `vdd-supply`, `auxiliaryos,vdd-microvolt`.
- `kernel/firmware/machine/`: validation and `machine_description_supply()`.
- `kernel/drivers/power/regulator/core/core.c`: fallback in `lookup_supply_node()`.
- `kernel/drivers/interaction/input/button/gpio-keys.c`: supply handling.
- `data/machine/retroid-pocket-duo.dts`: the `lid` entry.
- Selftests under `kernel/tests/`.

## 8. Open items and risks

- **Item 23, RPMh requests during probe.** In r4, the same `set_voltage` and
  `enable` on another LDO from inside a probe at about 6 s never let boot reach
  ADB; from a delayed work at about 46 s (r6, r7) every call returned at once.
  The cause is not known and is tracked separately. This design does not depend
  on it being fixed: no regulator call runs in probe (section 5.2), and the
  worker's first call runs after probe returns. It may still run early in boot,
  so the device test watches for the same stall.
- **Unknown part.** The timing is the reference part's; the device test
  measures the real settle time.
- **Rail mapping inferred.** LDOG2 is established by r7; the DSP string order
  is supporting evidence only.

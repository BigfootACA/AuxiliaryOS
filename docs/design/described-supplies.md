# Described supplies, and a powered hall switch

Design date: 2026-11-30. Source baseline: `2ea5cc788` (`feat/qcs7790-smp2p`).
Status: revision 5, for review by two non-author model families. Revisions 1
(`5202234ad`), 2 (`a8e96e79f`), 3 (`c524e5ff8`) and 4 (`0f57cf708`) were
reviewed by DeepSeek V4 Flash and Tencent HY4; appendices A to D list each
finding and where it is answered. Revision 5 drops the asynchronous power-up
of revisions 3 and 4 (appendix D). Nothing is implemented;
the diagnostic branch `diag/lid-bias` is evidence only and is never merged.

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
datasheet and measures the timing on the device (section 6.2).

## 2. Decisions

1. **A generic machine-description rule, "described supplies".** A
   `devices/<name>` entry may state, for the node it targets, a supply that the
   target's binding defines but the live DT leaves out, naming the regulator
   node by path. The registry admits supplies per *binding*, never per board
   (section 3.4).
2. **Only the embedded set may describe a supply**, and only to a regulator the
   registry row's provider rules accept (section 3.5). A runtime `Load` or
   `machine_dtb=` cannot add or change one.
3. **No voltage in the description.** The consumer's binding states what it
   needs; the regulator node's DT range bounds it (section 4).
4. **The hall switch powers its sensor synchronously in probe**, waits for
   valid output, and only then registers its input device; any failure
   unwinds in reverse order and leaves no `SW_LID` device. Remove is the
   synchronous reverse. A regulator call stuck inside RPMh itself is an
   RPMh-layer fault, outside this design (section 5.6).
5. **One suspend policy: the supply stays on while the device is bound**, in
   every state, so the lid can always wake the device (section 5.4).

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
- The path is a full path from `/`. Aliases and `__symbols__` labels are not
  resolved (as §4.1 already rules for targets), so one string names exactly one
  node or none.
- The target is named by the usual rules (§4.1): `target-compatible` when the
  compatible is unique among candidates, as `qcom,hall-switch` is on this
  device; `target-path` otherwise.

### 3.2 Resolution

At activation, for each `<supply>-supply-node` property of a resolved entry,
in this order:

1. The registry (section 3.4) must have a row whose consumer binding is one of
   the target's compatibles and whose supply name is `<supply>`. Otherwise the
   property is unregistered: reported at INFO and not served, as for any
   unregistered property.
2. The description must come from the embedded set (section 3.5). From any
   other source the property is `rejected: not embedded`.
3. If the live target already has `<supply>-supply`, the property is
   `shadowed` (§7: the live DT wins).
4. The path must name an enabled live node that is not the target, and the
   row's provider rules (section 3.5) must accept it. Otherwise `rejected`,
   with the failed rule as the reason.
5. Two resolved entries stating the same supply for the same node reject that
   property for both (§4.2 step 5).

Each failure is a resolution failure of that property only (§4.3): other
entries and sections still apply.

A property that passes is `resolved`. Whether the regulator has registered is
not known at activation; section 3.3 reports it later as `pending` or `bound`.

### 3.3 Consumer side: the regulator core

`lookup_supply_node()` in `kernel/drivers/power/regulator/core/core.c` resolves
`<id>-supply` from the consumer's node. When the live node has no such property
(today `ENOENT`), it asks the description:

```c
/* The described supply for a live node, as a live of_node. */
int machine_description_supply(const of_node *target, const char *supply,
			       of_node *regulator);
```

- returns `0` and the cached live regulator node when a `resolved` property
  exists for that target and supply;
- returns `ENOENT` otherwise, so every caller without a description sees
  exactly today's behaviour, including `regulator_get_optional()` returning
  `ENODEV`.

From there the lookup is the one a DT phandle gets: `find_rdev_by_node_locked()`,
and `EPROBE_DEFER` with `device_defer_supplier()` while no regulator has
registered for that node. The core records the outcome on the property with
`machine_description_supply_status()`: `pending` while the consumer defers,
`bound` once a consumer has the regulator. A regulator that never registers
leaves the consumer deferred and listed by the device core's existing
deferred-device report, and the property stays `pending` in `Info`, so it is
diagnosable rather than shown as working. Nothing waits on it: a deferred
consumer does not hold up boot.

Consumers do not change: a driver calling `regulator_get_optional(dev, "vdd")`
gets the described supply with no description-specific code.

### 3.4 Registry: per binding, not per board

A described-supply row admits one `(consumer binding, supply name)` pair and
its provider rules. It is added like any registry row (§8), and only when all
three tests of §2.2 hold for that pair:

1. the consumer binding defines `<supply>-supply`, in the tree, before the row
   lists it;
2. the consumer is generic code with no branch on machine identity;
3. the supply records wiring: which rail feeds the device.

A row names a binding and a supply, never a machine; which rail a given machine
uses is the data in that machine's file. The implementation looks the pair up
in a table built from the registry; it has no code path specific to any
binding.

| Section / property | Owner | Units and semantics | Precedence | Kind | After runtime replacement |
|---|---|---|---|---|---|
| `devices/*` `<supply>-supply-node` | regulator core | Path of the live regulator node that the consumer binding's `<supply>-supply` would reference. Admitted pairs and their provider rules are listed below. | Live `<supply>-supply` > described supply; outcome (`resolved`, `shadowed`, `rejected`, `pending`, `bound`) in `Info` | boot-only, embedded set only | ignored until the next boot |

Admitted pairs:

| Consumer binding | Supply | Provider rules (section 3.5) |
|---|---|---|
| `qcom,hall-switch` (docs/design/lid-switch-binding.md) | `vdd` | provider class `qcom,rpmh-vrm-regulator` or `regulator-fixed`; LDO only; range covers the binding's request (1.8 V to 1.9 V, or `auxiliaryos,vdd-microvolt`); exclusive; no parent supply; not always-on or boot-on |

A voltage, a delay or an always-on flag is **not** a supply fact and is not
added (§2.2).

### 3.5 Trust and provider rules

Revision 1 let a description point a supply at any regulator. A described
supply changes which rail a driver turns on and at what voltage, which is more
than the SMBIOS strings and panel rotation machine-description §5.3 bounds a
wrong description to. This revision bounds it again:

- **Embedded set only.** Described supplies, like described children (§4.4,
  "Lifetime"), come only from descriptions compiled into the kernel. Those are
  reviewed in the tree like code and covered by the boot image's verification.
  `machine_dtb=` and runtime `Load` cannot add, change or remove one; a
  property from those sources is `rejected: not embedded`. §5.3 gains this
  sentence: "A registered property that changes hardware state (section 8,
  described supplies) is honoured only from the embedded set."
- **Provider rules**, checked at activation against the live node the path
  names, all of which must hold:
  - **class**: the node, or its parent for RPMh regulators whose `regulator-name`
    node is a child of the resource node, has a compatible in the row's
    provider classes. A CPU, GPU, display or camera rail is in the same class as
    an LDO, so class alone is not enough; the next three rules close that;
  - **range**: the node's `regulator-min-microvolt` and
    `regulator-max-microvolt` cover the consumer's requested range, so the
    regulator core can satisfy the request without leaving the node's own
    limits (it refuses anything outside them in any case);
  - **exclusive**: no enabled live node other than the target references the
    provider through a `*-supply` property and has a driver that matches it.
    Nodes with no matching AuxiliaryOS driver are ignored, because they will
    never take the regulator: on the handheld, LDOG2's only reference is
    `periph-6c2-supply` of `regulator-ocp-notifier`, which no AuxiliaryOS
    driver binds (its device stays `stopped`). A rail that a bound driver
    shares cannot be described, so a described consumer can never change the
    voltage another consumer relies on;
  - **LDO only** (rows that say so, as the hall switch's does): for an RPMh
    regulator, `qcom,regulator-type` names an LDO (`pmic5-ldo` and the like)
    and `qcom,resource-name` starts with `ldo`; SMPS, BOB and ARC level
    resources, which feed CPUs, GPUs, displays and memory, are rejected;
  - **no parent supply**: the provider names no supply of its own in the live
    DT, so turning it on takes no other rail's lock (section 5.6);
  - **not always-on**: a node with `regulator-always-on` or
    `regulator-boot-on` is rejected; such a rail already belongs to the
    platform, and a consumer turning it off on remove would be wrong.

With these rules a wrong embedded description can at worst turn on, at a
voltage inside its own DT limits, a regulator that nothing else in AuxiliaryOS
uses. That is the bound the security section states.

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
2. **The regulator's DT range bounds it.** `regulator_set_voltage()` refuses a
   request outside the regulator node's `regulator-min/max-microvolt`, and the
   range rule (section 3.5) has already checked it fits. LDOG2's range is
   1.08 V to 2.0 V.

Because a described provider is exclusive (section 3.5), no other consumer sees
the voltage change; the peer-intersection logic of the regulator core
(`control.c:27-31`) still applies unchanged if a live-DT supply is ever shared.

Why not a microvolt value in the description: it would be the first voltage a
description carries, against §2.2, and it is not needed, because the needed
voltage is a property of the consumer (what its datasheet requires), not of
the machine.

Why a request and not just enabling the rail: in AuxiliaryOS this rail
registers at its `qcom,init-voltage` of 1.08 V (r5), below the sensor's
1.65 V minimum.

## 5. The hall switch with a supply (gpio-keys)

### 5.1 Binding addition (docs/design/lid-switch-binding.md)

- `vdd-supply` (optional): the sensor's supply. Requested at 1.8 V to 1.9 V
  unless `auxiliaryos,vdd-microvolt` says otherwise. These are the binding's
  formal semantics and are written into lid-switch-binding.md, not only here.
- Without `vdd-supply`, in the live DT or described, the switch behaves exactly
  as today.

### 5.2 Probe: synchronous power-up

Everything happens in probe, in order, on the probing thread. There is no
power-up thread, no deadline timer and no deferred release; revisions 3 and 4
had them, and appendix D explains why they are gone.

1. `regulator_get_optional(dev, "vdd")`. `ENODEV`: no supply, today's path,
   unchanged. `EPROBE_DEFER`: defer, as for any missing supplier; a deferred
   device is retried later by the device core and nothing waits on it, so a
   regulator that never registers never holds up boot (3.3). Another error:
   fail the probe.
2. Request the GPIO and apply the default pinctrl state, as today.
3. `regulator_set_voltage(1.8 V, 1.9 V)`, then `regulator_enable()`. An
   `EBUSY` (RPMh had no free TCS or the same resource in flight,
   `rpmh-rsc/core.c:333-376`) is retried up to three times, 10 ms apart; any
   other error, or a fourth `EBUSY`, fails the step.
4. Wait **150 ms** (5.3).
5. Read the line, register the input device with that state, enable the
   interrupt, start the gpio-keys worker and rescan once after the interrupt is
   enabled, all as today.

Each step that creates something sets a resource flag in the driver data,
cleared when that thing is released: `supply_held`, `supply_enabled` (only
after `enable` returned 0), `gpio_held`, `input_registered`, `irq_enabled`,
`worker_started`.

**A failure in steps 3 to 5** is a supply problem, not a reason to retry:
unwind in reverse order by flag (stop the worker, disable the interrupt,
unregister the input device, disable the supply, put it, release the GPIO),
log one WARN ("lid switch unpowered: <step>: <error>"), and return the error.
The probe does not return `EPROBE_DEFER` for these, so the device does not
come back into the deferred list; it ends `failed`, and **no `SW_LID` input
device exists**, so nothing reads a clamped line as a closed lid. A rebind
(`Reprobe`) tries again.

If an unwind step itself fails (for example the disable), its flag stays set,
the probe sets `dev->remove_pending` as gpio-keys already does when its
cleanup fails (`gpio-keys.c:432`), and returns the error; the device core then
keeps the device's ownership (`driver.c:539-545`) and the retried remove
(5.4) finishes the steps whose flags are still set.

**Boot cost.** Steps 3 and 4 run on the synchronous boot path
(`driver_scan_all()`, `kernel/main.c:396`): one RPMh request pair, measured at
1 to 124 ms about 7 s into boot (r9, r10), and the 150 ms wait, once per boot
on a machine with a powered hall switch.

### 5.3 Settle wait

150 ms. The datasheet gives the period `Tp` as 50 ms typical, 100 ms maximum,
and states "After applying power supply, it takes one cycle of period (TP) to
become definite output" (ROHM No.10045EGT02, 2011.12 Rev.G, page 8, BU52053NVX
table, note ※22; startup time 48 µs, page 22). 150 ms is the maximum period
plus half of it. The device test (section 6.2) can lengthen it, never shorten
it.

### 5.4 Remove

Synchronous, in reverse order of probe, by flag: stop the worker, disable the
interrupt, unregister the input device, disable the supply if
`supply_enabled`, put it if `supply_held`, release the GPIO if `gpio_held`.

- Every step runs, even after an earlier one failed. A step that fails leaves
  its flag set; the remove returns the first error.
- The device core keeps a device whose remove failed bound with
  `remove_pending` and calls remove again on the next unbind
  (`driver_call_remove_impl()` in `driver.c`); that call redoes only the steps
  whose flags are still set, so nothing is released twice.
- **The driver never frees `dev->data`.** The device core allocates it with the
  device (`device.c:295`) and a later probe on the same device, including
  `Reprobe`, uses the same pointer (`gpio-keys.c:355`). Remove only releases
  what the flags name; the next probe starts from cleared flags.

#### 5.4.1 Releasing the handle: a planned regulator core change

Today `regulator_put_checked()` first restores the voltage request
(`regulator_set_voltage(reg, 0, INT_MAX)`) and returns early if that fails,
before it unlinks the consumer and lowers `open_count`
(`kernel/drivers/power/regulator/core/core.c:554`), and `regulator_put()`
ignores that error (`core.c:571`). A failed put therefore leaks the consumer.

**The implementation series will change this**, with its own red and green
in `regulator-selftest`: the consumer is always unlinked, `open_count` always
lowered and the handle always freed; the voltage and load re-evaluation over
the remaining consumers runs after the unlink, and its error is returned and
logged without undoing the release. The existing selftest that expects
`regulator_put_checked()` to fail with the handle kept will change with it.
The rail keeps its last voltage if the re-evaluation fails, which no remaining
consumer can object to: their own requests were already in force. With that
change a put always clears `supply_held`. Until it is merged, this design is
not implemented.

### 5.5 Suspend

One policy, the same as decision 5: **while the device is bound, its supply
stays on in every power state, including any future system suspend.** It is
turned off only by remove, or by the unwind of a probe that fails (after which
the device is not bound). The sensor draws 5 µA typical, 8 µA maximum
(page 8), so there is nothing to save, and the lid must be able to wake the
device whether or not the node has `wakeup-source` (the handheld's node does
not; Android arms the line for wake regardless, `irq_set_irq_wake` in
`hall_switch.ko`). Arming the interrupt for wake, and rescanning on resume,
belong to the suspend design; this design only guarantees that the sensor is
powered when that design needs it.

### 5.6 A regulator call that does not return

The regulator calls run in probe, on the boot path. What bounds them:

- `rpmh_send_active()` returns `EBUSY` at once when no TCS is free or a command
  for the same resource is in flight (`kernel/drivers/soc/qcom/rpmh-rsc/core.c:333-376`);
- `rpmh_wait_for_tcs()` polls at most 10 ms before returning `ETIMEDOUT`
  (`core.c:293-305`; bounded by iteration count before the timer is up);
- the regulator core and the RPMh regulator driver hold the rail's rdev lock
  and `rpmh_downstream_data.lock` (`qcom-rpmh-regulator/downstream-requests.c:80`)
  only inside one call, and no other AuxiliaryOS consumer uses the rail
  (exclusive rule, 3.5) or its parent (no-parent-supply rule, 3.5).

A call stuck beyond those bounds means RPMh or its hardware has stopped
answering. That stops every RPMh consumer that boots after it (display, UFS,
USB and the rest make RPMh requests during boot too), whichever asked first;
running the hall switch's call on another thread would not let boot finish.
**It is an RPMh-layer fault, outside this design, and accepted as a known
residual risk.** The intermittent boot stall (section 8) is a separate,
independent problem; nothing here depends on its cause.

## 6. Tests

### 6.1 QEMU selftests

Written first, red on the pre-change commit or by mutation:

- **Description validation and resolution:** a `vdd-supply-node` entry
  resolves; an unregistered `(binding, supply)` pair is not served; a property
  from a non-embedded source is `rejected: not embedded`; a target that already
  has `vdd-supply` shadows it; two entries for the same node reject the
  property; a path to the target itself, to a disabled node, to a node under a
  disabled ancestor, to a node outside the provider classes, to a non-LDO, to a
  node whose range does not cover 1.8 V to 1.9 V, to an always-on or boot-on
  regulator, to a regulator with a parent supply, and to a rail another enabled
  node with a matching driver references, is each rejected with its reason; a
  reference from a node with no matching driver does not count.
- **Runtime sources, end to end:** after a runtime `Load` of a description
  with a described supply, and after `Clear`, the bound hall switch's supply is
  unchanged and `Info` shows the loaded property `rejected: not embedded`.
- **Regulator core:** `regulator_get_optional(dev, "vdd")` on a node without
  `vdd-supply` returns the described regulator; without a description it still
  returns `ENODEV`; a described regulator that has not registered defers, and
  the property shows `pending`, then `bound` once it registers.
  After the planned core change (5.3.2), `regulator_put_checked()` whose
  voltage re-evaluation fails still unlinks the consumer, lowers `open_count`
  and returns the error; this test is red on today's `core.c:554`.
- **Hall switch, with a fake regulator and a fake GPIO chip:**
  - probe requests 1.8 V to 1.9 V, enables, waits 150 ms, and only then reads
    the line and registers the input device and the interrupt;
  - an `EBUSY` from `enable` is retried three times 10 ms apart; a fourth, or
    any other error from `set_voltage` or `enable`, unwinds: no input device
    is registered, the supply is not left enabled, the handle is put, the GPIO
    released, one WARN is logged, and probe returns the error (not
    `EPROBE_DEFER`); the regulator's open and use counts are as before probe;
  - a failure of the input registration and of the interrupt request after the
    supply is enabled each unwind the same way, and disable the supply;
  - `regulator_get_optional()` returning `EPROBE_DEFER` defers the probe with
    nothing held, and the device probes once the regulator registers;
  - an unwind whose disable fails leaves `supply_enabled` and `supply_held`
    set and `remove_pending`; the retried remove disables and puts, and the
    counts return to their values before probe;
  - remove after a successful probe releases in reverse order and leaves the
    counts as before probe; a remove whose input unregister fails returns the
    error, keeps that flag and releases everything else; the next remove
    finishes with no double release; `dev->data` is the same pointer
    throughout and is not freed by the driver;
  - `Reprobe` after a successful remove powers the switch up again on the same
    `dev->data`;
  - no supply: today's behaviour unchanged (existing lid-switch suite).

### 6.2 On the device

RAM boots after review and merge. A boot that stalls before ADB (section 8) is
recorded as a stall and rerun; it is not a hall result.

- the description resolves and `Info` lists `vdd-supply-node` as `bound`;
- settle time: after power-up, the line is sampled every millisecond with the
  lid open, five boots, over a window of `max(300 ms, 2 × W)`, where `W` is the
  settle wait in the build under test. `t` is the latest time after `enable`
  returned at which the line last changed. **Pass:** the line is stable before
  the window ends in every boot, and `W ≥ 1.5 × t` for the largest `t`. **Fail,
  not settled:** any boot where the line still changes at the window's end.
  **Fail, wait too short:** `W < 1.5 × t`; then `W` becomes `1.5 × t` rounded up
  to 10 ms (never below 150 ms), the image is rebuilt and the five boots are
  repeated with the new `W`;
- a person opens and closes the lid several times: `SW_LID` follows each
  change and the IRQ count rises;
- LDOG2's `State` shows one user while bound and none after an unbind.

## 7. Files

- `docs/design/machine-description.md`: rule in §4.4, row in §8, sentence in
  §5.3.
- `docs/design/lid-switch-binding.md`: `vdd-supply`, `auxiliaryos,vdd-microvolt`,
  the rule that a powered switch has no input device until its sensor is valid.
- `kernel/firmware/machine/`: validation, provider rules,
  `machine_description_supply()` and its status.
- `kernel/drivers/power/regulator/core/core.c`: fallback in `lookup_supply_node()`;
  `regulator_put_checked()` will always release (5.3.2), with
  `regulator-selftest` updated.
- `kernel/drivers/interaction/input/button/gpio-keys.c`: supply handling.
- `data/machine/retroid-pocket-duo.dts`: the `lid` entry.
- Selftests under `kernel/tests/`.

## 8. Open items and premises

- **Item 23, intermittent boot stall: an independent problem.** It happens
  without any diagnostic code: of four consecutive RAM boots of `423a6bbdc`
  (the merged gamepad and lid switch, no diagnostics, no hook), the fourth
  stalled with the same signature as r4 and r8 (USB gadget up at 17 s, no ADB
  until the 300 s timeout); the series stopped there by rule. Across all of
  this device's RAM boots on 2026-11-30, 3 of 14 stalled (r4, r8, base4). Its
  cause is unknown and is investigated separately (screen console photographs,
  then bisection), together with the display-console/bootlogo flake. **This
  design does not depend on its cause**: section 5.6 lists what holds whether
  or not a regulator call returns, and no protection here relies on the stall
  being unrelated to regulators. A stall inside RPMh is the residual risk
  stated in section 5.6.
- **Unknown part.** The timing is the reference part's; section 6.2 measures it.
- **Rail mapping inferred.** LDOG2 is established by r7; the DSP string order
  is supporting evidence only.

## Appendix A. Review of revision 1

(Kept as written for revision 2. The answers to Flash 1 and 2 and HY4 4, which
relied on regulator calls returning, are superseded by appendix B.)

DeepSeek V4 Flash (`review-hallsupply-flash-20261130.md`, must_fix=5):

1. Boot stall from a call that never returns: section 5.5 (the RPMh path is
   bounded, the stalls were unrelated, measured in r9 and r10); probe makes no
   power-up call (5.3); the locks a call holds are bounded (5.5); test for a
   slow enable holding its lock (6.1).
2. Remove against a blocked worker: the worker's calls are bounded and it
   checks `stopping` during the wait and before each retry, so remove joins it
   and then disables and puts in that order (5.3).
3. Lifetime of the handle on probe failure and shared rails: the handle is in
   the driver data and put on every failure (5.3); `supply_enabled` guards
   disable (5.2); a described provider must be exclusive (3.5), so a shared
   rail cannot be described; counts tested (6.1).
4. Suspend contradiction: one policy, always on while bound (5.4).
5. Any regulator as provider: embedded set only, provider class, range,
   exclusivity and not-always-on rules; `pending` and `bound` states for a
   regulator that has not registered (3.2, 3.3, 3.5); tests (6.1).
   Also: the test wording now says probe makes only the get call; the device
   test has a pass threshold (6.2).

Tencent HY4 (`review-hallsupply-hy4-20261130.md`, must_fix=3):

1. Registry as a board list: rows admit `(binding, supply)` pairs with the
   three §2.2 tests, and the implementation is table-driven (3.4).
4. Early-boot stall and the join in remove: as Flash 1 and 2 (5.3, 5.5).
5. Suspend: as Flash 4 (5.4).
6. Path validation: full paths only, no aliases (3.1); provider rules (3.5);
   `pending` for an unregistered regulator, which never holds up boot (3.3).
7. Lifetime and shared counts: as Flash 3 (5.2, 5.3, 3.5).
8. Security: as Flash 5 (3.5).
10. Tests: section 6 extended as listed there.

## Appendix B. Review of revision 2

(Kept as written for revision 3. The power-up thread it describes is removed
in revision 5; see appendix D.)

DeepSeek V4 Flash (`review-hallsupply2-flash-20261130.md`, must_fix=3):

- B1, isolation of a stuck worker: the power-up runs on its own thread off the
  boot path, under a 2 s start deadline enforced by a timer (5.3); remove waits
  at most 3 s and otherwise hands the release to the thread through a
  reference count, freeing nothing the thread may touch (5.3, 5.5); what a call
  that never returns can still hold up is listed, without assuming it returns
  (5.6); a test with an `enable` that never returns (6.1).
- B2, put as a release: one owner, the `hall_supply` object, put once with the
  pointer cleared (5.2); cleanup runs every step instead of returning early
  (5.3); `regulator_put_checked()` always unlinks and lowers the count, a core
  change with its own test (5.3.2); tests for put failure, IRQ and input
  unregister failures and double put (6.1).
- B3, the device threshold: pass is `W ≥ 1.5 × t` for the wait `W` under test,
  with an unsettled line a failure and the window `max(300 ms, 2 × W)` (6.2).
- Also: disabled-ancestor rejection test and runtime `Load`/`Clear` end-to-end
  test (6.1).

Tencent HY4 (`review-hallsupply2-hy4-20261130.md`, must_fix=1):

- The stuck-worker protection: as Flash B1 (5.3, 5.5, 5.6, 6.1), and section 8
  now states that no protection relies on the stall's cause.
- Residual trust (a CPU, GPU or display rail of the same class): the provider
  rules add LDO-only and no-parent-supply (3.5).
- The `data->lock` citation: it is `rpmh_downstream_data.lock`, taken in
  `qcom-rpmh-regulator/downstream-requests.c:80` (5.3).

## Appendix C. Review of revision 3

(Kept as written for revision 4. The thread, deadline timer and `leaked` state
it describes are removed in revision 5; see appendix D.)

DeepSeek V4 Flash (`review-hallsupply3-flash-20261130.md`, must_fix=2):

1. `leaked` had no terminal state, and the thread freed driver data the device
   core still used: the thread now frees nothing; `leaked` is terminal for its
   thread; every remove while the thread runs returns `EBUSY` at once without
   touching data or counts; the remove after `thread_done` frees and succeeds;
   the device core keeps `dev->data` across a failed remove and retries it; at
   most one leaked thread per device, since a `remove_pending` device refuses
   probe (5.2, 5.3, 5.5). A failed `disable` keeps the handle for the next
   remove (5.3). Section 5.4 now names `live` as the state whose supply stays
   on, removing the contradiction with `failed`.
2. No arbitration between the timer and the thread, and no timer lifetime:
   every state change is one check-and-set under the object's lock; the timer
   fails only `powering` or `settling`, the thread claims `publishing` only from
   `settling` (5.2); cleanup acts on resource flags, not on a state snapshot;
   remove cancels the timer with `ktimer_cancel()`, which waits for a running
   handler, before anything is freed (5.3).
3. Tests added: the gate reopened, then unbind and `Reprobe`; repeated unbinds
   while stuck; a late `enable` success after the deadline; a failing
   `disable`; remove before the deadline cancelling the timer; both orders of
   the timer and the `publishing` claim (6.1).

Tencent HY4 (`review-hallsupply3-hy4-20261130.md`, must_fix=2):

- A, a call stuck inside the regulator core or RPMh cannot be isolated:
  accepted as a known residual risk. Section 5.6 states the boundary: what
  the hall switch guarantees (off the boot path, none of its own locks held
  across a call, `failed` at 2 s, remove within 3 s), and that a call stuck
  beyond RPMh's own bounds (`EBUSY`, 10 ms TCS wait, `rpmh-rsc/core.c:293-305`
  and `:333-376`) is an RPMh-layer fault affecting all consumers, outside this
  design.
- B, the document described the core change as done: section 5.3.2 now
  describes it as a change the implementation series will make, with its own
  red and green in `regulator-selftest`, and says the existing test changes
  with it.
- Also: the `remove_pending` citation is corrected (the probe sets it, as
  `gpio-keys.c:432` does; the device core keeps ownership and retries the
  remove, `driver.c:539-545` and `driver_call_remove_impl()`); a deadline
  passed before `enable` returns 0 still sets `supply_enabled`, so the counts
  match when the thread disables (5.3).

## Appendix D. Review of revision 4, and the simplification

The main session's ruling on the fourth round: the defects of revisions 3 and
4 came from the asynchronous lifetime itself (a power-up thread, a deadline
timer, a `leaked` state). Revision 3 already accepted that a call stuck inside
RPMh is an RPMh-layer fault affecting every consumer and outside this design;
given that, the thread added no protection, only races. Revision 5 powers the
sensor synchronously in probe and removes the thread, the timer and the
`leaked`/`done` states (5.2 to 5.6). The registry (3.4), the trust boundary
(3.5) and the `pending`/`bound` states (3.3) are unchanged.

DeepSeek V4 Flash (`review-hallsupply4-flash-20261130.md`, must_fix=5):

1. A successful remove freed `dev->data`, which `Reprobe` reuses: the driver
   never frees `dev->data`; the device core owns it (`device.c:295`) and remove
   releases only what the resource flags name (5.4). Test: `Reprobe` after a
   remove on the same pointer (6.1).
2. No mutual exclusion between remove and `publishing`: there is no
   `publishing`; probe and remove are serialized by the device core
   (`driver_call_remove_impl()` refuses a remove while `probe_running`), and
   everything a probe creates exists before it returns.
3. `held` had no thread, so remove waited for a `thread_done` that never came:
   there is no thread to wait for.
4. `thread_done` was published before the thread exited: there is no thread.
5. Decision 5 and section 5.4 disagreed on suspend: both now say "while the
   device is bound", and a failed probe leaves no bound device (2, 5.5).

Tencent HY4 (`review-hallsupply4-hy4-20261130.md`, must_fix=1):

1. A remove that failed still freed the data: remove frees nothing the device
   core owns; a failed step keeps its flag, the remove returns the error, and
   the retried remove finishes only the steps still flagged, with no double
   release (5.4). Tests: a failing input unregister, then the retried remove
   (6.1).

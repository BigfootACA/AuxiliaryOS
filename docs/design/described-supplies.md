# Described supplies, and a powered hall switch

Design date: 2026-11-30. Source baseline: `2ea5cc788` (`feat/qcs7790-smp2p`).
Status: revision 7, for review by two non-author model families. Revisions 1
to 6 (`5202234ad`, `a8e96e79f`, `c524e5ff8`, `0f57cf708`, `d5e6f89bf`,
`9c3bcfc67`) were
reviewed by DeepSeek V4 Flash and Tencent HY4. Revision 5 dropped the
asynchronous power-up of revisions 3 and 4. The appendices index every finding
against the current sections: A to C for rounds 1 to 3 (superseded answers
removed), D for round 4, E for round 5, F for round 6. Nothing is implemented;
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
   valid output, and only then registers its input device. A failure unwinds
   in reverse order: when the unwind completes, no `SW_LID` device is left and
   the supply is off; when an input-side unwind step fails, the device stays
   `unwind-pending` with the supply on until a later remove finishes (5.2).
   Remove is the synchronous reverse. A regulator call stuck inside RPMh itself is an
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
voltage inside its own DT limits, a regulator that no node the live DT shows
and an AuxiliaryOS driver binds is using. That is the bound the security
section states, and it is no wider: the rules see only what the device tree
says. A *-supply reference from a node no AuxiliaryOS driver binds is not
counted (`shared_by()` skips it), and a load the device tree does not describe
at all is invisible, so such a rail can still be turned on. Where a
description is selected by a generic model and board id, that is a residual
risk the machine's data commit names.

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
2. Apply the default pinctrl state, as today.
3. `regulator_set_voltage(1.8 V, 1.9 V)`, then `regulator_enable()`. An
   `EBUSY` (RPMh had no free TCS or the same resource in flight,
   `rpmh-rsc/core.c:333-376`) is retried up to three times, 10 ms apart; any
   other error, or a fourth `EBUSY`, fails the step.
4. Wait **150 ms** (5.3).
5. Request the GPIO and read the line, register the input device with that
   state, register the interrupt, start the gpio-keys worker, enable the
   interrupt and rescan once, all as today. The GPIO is requested only now so
   that nothing reads the line before the sensor is valid; teardown still
   releases it last (5.4).

Each step that creates something sets a resource flag in the driver data,
cleared when that thing is released: `supply_held`, `supply_enabled` (only
after `enable` returned 0), `gpio_held`, `input_registered`, `irq_enabled`,
`worker_started`.

**A failure in steps 3 to 5** is a supply problem, not a reason to retry:
unwind in reverse order by flag, with exactly the rules of remove (5.4: the
input side in order, stopping at the first failure; the supply side only when
the input side is clear; put only after a successful disable; the GPIO last),
log one WARN ("lid switch unpowered: <step>: <error>"), and return the error.
The probe does not return `EPROBE_DEFER` for these, so the device does not
come back into the deferred list. What the device is left in depends on how
far the unwind got:

- **The unwind completed**: the device ends `failed`; **no `SW_LID` input
  device exists** and the supply is off and put, so nothing reads a clamped
  line as a closed lid. A rebind (`Reprobe`) tries again.
- **An unwind step failed** (stopping the worker, releasing the interrupt,
  unregistering the input device, or the disable): the device is left
  **`unwind-pending`**. Its flags say exactly what still exists: the `SW_LID`
  input device may still be registered, and the supply stays enabled and held,
  since the supply side is not reached while the input side is not clear (or
  the disable failed). The probe logs an ERROR naming the step, sets
  `dev->remove_pending` as gpio-keys already does when its cleanup fails
  (`gpio-keys.c:432`), and returns the error; the device core keeps the
  device's ownership (`driver.c:539-545`), and the next remove or `Reprobe`
  continues from the step that stopped, by flag (5.4).

**Boot cost.** Steps 3 and 4 run on the synchronous boot path
(`driver_scan_all()`, `kernel/main.c:396`): one RPMh request pair, measured at
1 to 124 ms about 7 s into boot (r9, r10), and the 150 ms wait, once per boot
on a machine with a powered hall switch.

**A GPIO that defers.** The GPIO is requested after the power-up (step 5). If
`gpiod_get()` returns `EPROBE_DEFER` there, because the GPIO controller has
not probed yet, the probe unwinds (the supply off and put) and defers, and the
next probe powers the sensor and waits 150 ms again. On the handheld the TLMM
probes long before gpio-keys, so this does not happen; elsewhere it costs a
power-up and a wait per deferred attempt, nothing more.

### 5.3 Settle wait

150 ms. The datasheet gives the period `Tp` as 50 ms typical, 100 ms maximum,
and states "After applying power supply, it takes one cycle of period (TP) to
become definite output" (ROHM No.10045EGT02, 2011.12 Rev.G, page 8, BU52053NVX
table, note ※22; startup time 48 µs, page 22). 150 ms is the maximum period
plus half of it. The device test (section 6.2) can lengthen it, never shorten
it.

### 5.4 Remove

Synchronous, in reverse order of probe, by flag, in two stages.

1. **Input side, in order, stopping at the first failure.** Each step may
   only run once the one before it has succeeded, because each one stops a
   user of the next: the worker and the interrupt handler both report through
   the input device (`input_event()`, `input_sync()`).
   1. Stop the gpio-keys worker. If that fails, the worker may still be
      running: keep `worker_started`, return the error, and do nothing else.
   2. Disable the interrupt and unregister its handler. If that fails, the
      handler may still run: keep `irq_enabled`, return the error, and do
      nothing else.
   3. Only then unregister the input device. If that fails, keep
      `input_registered` and return the error.

   **While any input-side flag is set, the remove does not touch the supply or
   the GPIO**: a device whose remove failed stays bound (`remove_pending`), and
   a bound device keeps its sensor powered (5.5).
2. **Supply side**, reached only when the input side is clear:
   - if `supply_enabled`, disable it. If the disable fails, keep
     `supply_enabled` and `supply_held` (the handle stays, so the next remove
     can disable it) and return the error; nothing is put while the rail may
     still be on;
   - then, if `supply_held`, put it with `regulator_put_checked()`, never
     `regulator_put()`, which ignores errors. On 0, clear `supply_held`. On an
     error, the regulator core has kept the handle for a retry (5.4.1): keep
     `supply_held`, return the error, and the next remove puts again. The
     handle is never put twice, because a failed put has not released it;
   - then release the GPIO if `gpio_held`.

- The device core keeps a device whose remove failed bound with
  `remove_pending` and calls remove again on the next unbind
  (`driver_call_remove_impl()` in `driver.c`); that call redoes only the steps
  whose flags are still set, so nothing is released twice.
- **The driver never frees `dev->data`.** The device core allocates it with the
  device (`device.c:295`) and a later probe on the same device, including
  `Reprobe`, uses the same pointer (`gpio-keys.c:355`). Remove only releases
  what the flags name; the next probe starts from cleared flags.
- The unwind of a failed probe (5.2) follows the same two stages and rules.

#### 5.4.1 Releasing the handle: the regulator core's contract

`regulator_put_checked()` first withdraws the consumer's load and voltage
requests (`regulator_set_load(reg, 0)`, `regulator_set_voltage(reg, 0,
INT_MAX)`); if either fails it returns the error **with the handle kept**, so
that the caller can retry, and only once both succeed does it unlink the
consumer, lower `open_count` and free the handle
(`kernel/drivers/power/regulator/core/core.c:541-569`). This is a deliberate
contract: `regulator-selftest` checks it ("failed load removal retains the
consumer handle for retry", "retry release preserves surviving votes",
`kernel/tests/drivers/regulator-selftest.c:110`, `:182-185`), and at least nine
drivers rely on it by keeping their pointer and retrying when the put fails
(for example `qcom-gcc/core/release.c:78`, `ath10k/power.c:94`,
`qcom-snps-eusb2.c:304`). `regulator_put()` drops that error (`core.c:571`)
and is not used here.

The hall switch follows the same contract (5.4), and this series does not
change `core.c`'s put. An earlier revision planned to make a failed put still
release the handle; that would have turned every one of those drivers' retries
into a second put of a freed handle, and it is withdrawn.

### 5.5 Suspend

One policy, the same as decision 5: **while the device is bound, its supply
stays on in every power state, including any future system suspend.** It is
turned off only when a remove, or the unwind of a failed probe, reaches the
supply side (5.4), which happens only after the input side is fully released.
A device left bound by a failed remove, or left `unwind-pending` by a failed
probe unwind, keeps its supply on, with one exception: when the disable
succeeded but `regulator_put_checked()` then failed, the handle is kept for
the retry (5.4.1) and the device stays bound with `remove_pending`, but the
rail is already off. That is a known state under the put contract; the input
side is gone by then, so nothing reads the unpowered line. The sensor draws 5 µA typical, 8 µA maximum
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
  The put contract (5.4.1) is already covered by `regulator-selftest` and
  is not changed.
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
  - **an unwind whose interrupt release fails** (the input registration
    succeeded, a later step failed, and the fake IRQ chip refuses the handler
    unregister): the device is `unwind-pending` with an ERROR logged; the
    `SW_LID` input device is still registered, the interrupt flag set, the
    supply enabled and held; `remove_pending` is set; the next remove, with the
    IRQ chip working, releases the interrupt, unregisters the input device,
    disables and puts the supply, and the counts return to their values before
    probe;
  - a remove whose worker stop fails returns the error and touches nothing
    else: the interrupt stays enabled, the input device registered, the
    supply on; a remove whose interrupt release fails leaves the input device
    registered; each next remove continues from the failed step;
  - remove after a successful probe releases in reverse order and leaves the
    counts as before probe;
  - a remove whose input unregister fails returns the error, keeps that flag,
    and leaves the supply enabled and held and the GPIO held; the next remove,
    with the unregister working, finishes everything with no double release;
  - a remove whose disable fails returns the error and keeps the handle
    (`supply_held` and `supply_enabled` set, use count unchanged); the next
    remove disables, puts, and the counts return to their values before probe;
  - a remove whose put fails the first time (the fake regulator refuses the
    voltage withdrawal) keeps `supply_held` and returns the error, and the
    regulator's open count is unchanged; the second remove, with the
    withdrawal working, puts successfully, the counts return to their values
    before probe, and there is no double put;
  - `dev->data` is the same pointer throughout and is not freed by the driver;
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
- `kernel/drivers/power/regulator/core/core.c`: fallback in `lookup_supply_node()`
  only; the put contract is unchanged (5.4.1).
- `kernel/drivers/interaction/input/button/gpio-keys.c`: supply handling.
- `data/machine/retroid-pocket-duo.dts`: the `lid` entry, in a later commit
  of its own (section 8).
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
- **The machine's entry comes separately.** The implementation series adds the
  mechanism, the regulator fallback and the driver; the handheld's `lid`
  entry (`target-compatible = "qcom,hall-switch"`, `vdd-supply-node` naming
  LDOG2) is a data commit of its own, made on top of the handheld's
  description once that is merged, and reviewed on its own. Until it lands,
  the handheld's hall switch keeps today's unpowered behaviour. That commit
  states what the rules guarantee on another board with the same model and
  board id, citing them, and the residual risk they leave (3.5).

## Appendices A to C. Reviews of revisions 1 to 3 (superseded)

The answers written for revisions 1 to 3 are **superseded by revision 5**
(appendix D): they described a worker-driven power-up (revision 2) and then a
power-up thread with a deadline timer and a `leaked` state (revisions 3 and
4), none of which exists any more. They are kept only in the history of this
file (`5202234ad`, `a8e96e79f`, `c524e5ff8`, `0f57cf708`). Where each finding
of those rounds is answered in the current design:

| Finding (round) | Answered in |
|---|---|
| Registry as a board list (HY4 r1) | 3.4 |
| Any regulator as provider; trust (Flash r1, HY4 r1, r2) | 3.5 (embedded only, class, LDO only, range, exclusive, no parent supply, not always-on) |
| Path validation; unregistered provider (HY4 r1) | 3.1, 3.2, 3.3 (`pending`, `bound`) |
| Voltage in the description (r1) | 4 |
| Boot stall from a call that never returns (Flash r1, r2; HY4 r1, r2, r3) | 5.6: bounded RPMh path; beyond it an RPMh-layer fault, a stated residual risk; the boot stall is independent (8) |
| Remove against a blocked or outliving thread (Flash r1 to r3) | no thread (5.2, 5.4) |
| Handle lifetime, double put, put failure (Flash r1, r2; HY4 r2, r3) | 5.4, 5.4.1 (the core's retry contract, unchanged) |
| Suspend policy (Flash r1, r3; HY4 r1) | decision 5, 5.5 |
| Device settle threshold (Flash r2) | 6.2 |
| Core change described as done (HY4 r3) | 5.4.1 (the change is withdrawn; the existing contract is used) |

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

## Appendix E. Review of revision 5

DeepSeek V4 Flash (`review-hallsupply5-flash-20261130.md`, must_fix=3):

1. A remove that put the handle after a failed disable: a failed disable now
   keeps the handle and both flags, the remove returns the error, and the next
   remove retries the disable; a put happens only after a successful disable
   or when the supply was never enabled (5.4). Test (6.1).
2. A put that returns an error after releasing: a put always clears
   `supply_held`; its error is logged and does not fail the remove, so no
   retried remove puts again (5.4, 5.4.1). Test (6.1).
3. A failed remove that still powered the sensor down while the device stays
   bound: the supply side runs only once the input side has fully succeeded,
   so a device left bound by a failed remove keeps its sensor powered, as 5.5
   promises (5.4). Test (6.1).

Tencent HY4 (`review-hallsupply5-hy4-20261130.md`, must_fix=2):

1. Appendix C still described the thread, timer and `leaked` states as
   current: the answers of rounds 1 to 3 are removed and replaced by an index
   of findings against the current sections (appendices A to C).
2. Section references to 5.3.2: corrected to 5.4.1 in 6.1 and 7.

## Appendix F. Review of revision 6

DeepSeek V4 Flash (`review-hallsupply6-flash-20261130.md`): must_fix=0.

Tencent HY4 (`review-hallsupply6-hy4-20261130.md`, must_fix=2):

1. The three input-side steps of remove are not independent: stopping the
   worker, then releasing the interrupt, then unregistering the input device
   now run in that order, each only after the one before succeeded, and the
   remove stops at the first failure with that flag kept (5.4). Tests (6.1).
2. "No `SW_LID` after a failed probe" and "the supply is off after a failed
   probe" held only for a completed unwind: both are now stated for that case,
   and a failed unwind step leaves the device `unwind-pending`, with what still
   exists named by its flags, the supply on, an ERROR logged, and the next
   remove or `Reprobe` continuing from the failed step (5.2, 5.5). Test of an
   unwind whose interrupt release fails (6.1).

## Appendix G. Withdrawing the planned regulator core change

Found while starting the implementation, after the design was final: the
planned change to `regulator_put_checked()` (always release, still return the
error) contradicts the regulator core's existing contract that a failed put
keeps the handle for a retry. That contract is tested
(`regulator-selftest.c:110`, `:182-185`) and at least nine drivers depend on it
by retrying the put; with the change, each retry would put a freed handle. The
main session ruled to withdraw the change: the hall switch uses
`regulator_put_checked()` under the existing contract (a failed put keeps
`supply_held` and fails the remove, the next remove retries), and the series
does not touch the core's put (5.4, 5.4.1, 6.1, 7). This supersedes the answer
to Flash round 5 item 2 in appendix E, which relied on the withdrawn change.

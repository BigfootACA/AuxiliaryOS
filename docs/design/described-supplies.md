# Described supplies, and a powered hall switch

Design date: 2026-11-30. Source baseline: `2ea5cc788` (`feat/qcs7790-smp2p`).
Status: revision 2, for review by two non-author model families. Revision 1
(`5202234ad`) was reviewed by DeepSeek V4 Flash and Tencent HY4; appendix A
lists each finding and where this revision answers it. Nothing is implemented;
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
4. **The hall switch turns its supply on from its worker, after probe returns**,
   and reports open with its interrupt off until the sensor's output is valid
   (section 5).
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
| `qcom,hall-switch` (docs/design/lid-switch-binding.md) | `vdd` | provider class `qcom,rpmh-vrm-regulator` or `regulator-fixed`; range covers the binding's request (1.8 V to 1.9 V, or `auxiliaryos,vdd-microvolt`); exclusive; not `regulator-always-on` |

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

### 5.2 States

Per hall key with a supply, owned by the driver data:

| State | Supply | `SW_LID` reported | Interrupt |
|---|---|---|---|
| `held` (after get, in probe) | handle held, not enabled | open (0) | off |
| `powering` (worker) | set_voltage then enable in progress | open | off |
| `settling` (worker) | enabled, waiting 150 ms | open | off |
| `live` | enabled | read from the line | on |
| `retry` (worker) | not enabled after an error | open | off |

`supply_enabled` is true only after `regulator_enable()` returned 0; disable is
called only when it is true, and clears it.

### 5.3 Driver behaviour

In probe:

1. `regulator_get_optional(dev, "vdd")`: the only regulator call in probe.
   `ENODEV`: no supply, today's path. `EPROBE_DEFER`: defer. Another error:
   fail the probe.
2. Request the GPIO and pinctrl as today, register the input device with
   `SW_LID` reported as **open** (0), and leave the line's interrupt
   **disabled**. Start the worker. Return.
3. **Every probe failure after step 1 puts the regulator.** The handle is a
   member of the driver data, and `gpio_keys_release()` puts it (never
   disables it: nothing has enabled it yet in probe).

In the worker, before its first scan:

1. `regulator_set_voltage(1.8 V, 1.9 V)`, then `regulator_enable()`; on success
   set `supply_enabled`.
2. Wait **150 ms**, checking `stopping` every 10 ms. The datasheet gives the
   period `Tp` as 50 ms typical, 100 ms maximum, and states "After applying
   power supply, it takes one cycle of period (TP) to become definite output"
   (ROHM No.10045EGT02, 2011.12 Rev.G, page 8, BU52053NVX table, note ※22;
   startup time 48 µs, page 22). 150 ms is the maximum period plus half of it.
   The device test (section 6.2) can lengthen it, never shorten it.
3. Read the line, report the state, enable the interrupt, and rescan once
   after enabling, as today.

On error from `set_voltage` or `enable`: log it with the error, stay in
`retry` with `SW_LID` open and the interrupt off, and try again after 1 s, then
2 s, 4 s, up to 30 s between tries, logging only when the error changes. Retries
continue while bound; each try checks `stopping` first. Reporting open while
the sensor is unpowered is the safe state: a lid-close policy (screen off)
never acts on a sensor that cannot be read, and the interrupt is never enabled
on a clamped line, so it cannot produce edges that look like lid events.

On remove (and on every probe failure after the worker started): disable the
interrupt, set `stopping`, join the worker, then disable the supply if
`supply_enabled`, then put it. The join is bounded (section 5.5), so remove
always completes, and the supply is never touched while the worker might still
be using the handle.

### 5.4 Suspend

One policy: **while the device is bound, its supply stays on in every state,
including any future system suspend.** It is turned off only on remove. The
sensor draws 5 µA typical, 8 µA maximum (page 8), so there is nothing to save,
and the lid must be able to wake the device whether or not the node has
`wakeup-source` (the handheld's node does not; Android arms the line for wake
regardless, `irq_set_irq_wake` in `hall_switch.ko`). Arming the interrupt for
wake, and rescanning on resume, belong to the suspend design; this design only
guarantees that the sensor is powered when that design needs it.

### 5.5 Can a regulator call block?

Revision 1 assumed an RPMh request might never return, from two boots (r4, r8)
that stalled before ADB. Further runs show that assumption was wrong:

- **The RPMh path is bounded by construction.** `rpmh_send_active()` returns
  `EBUSY` at once when a TCS is busy or a command for the same resource is in
  flight, and `rpmh_wait_for_tcs()` polls at most 10 ms before returning
  `ETIMEDOUT` (`kernel/drivers/soc/qcom/rpmh-rsc/core.c:293-376`). The RPMh
  regulator driver has no retry loop. No regulator notifier is registered on
  this platform. The regulator core drops `rdev->lock` before it publishes the
  change on the bus (`control.c:70-71`, `core.c:578-588`). So a regulator call
  holds `rdev->lock` (and the RPMh regulator's own `data->lock`) for at most
  the bounded RPMh time, and every other consumer waiting on those locks waits
  at most that long.
- **The stalls were not caused by regulator calls.** r9 and r10 ran the same
  set-voltage, enable, disable sequence about 7 s into boot, the time of the r4
  stall, on a dedicated thread (r9) and on the system workqueue exactly as r8
  did (r10, the r8 image unchanged): every call returned within 1 to 124 ms and
  boot completed. The r8 image stalled once and booted normally once. Both
  stalls have the same signature (USB gadget up, no ADB until the 300 s
  timeout) and are tracked as an intermittent boot stall, independent of this
  design (open item 23; baseline rate in section 8).

So the worker's regulator calls are bounded, the worker can always be joined,
and remove does not need a "never returns" path. Probe still makes no
`set_voltage` or `enable` call, because powering up and waiting 150 ms has no
place on the synchronous boot path (`driver_scan_all()` runs every probe in
turn, `kernel/main.c:396`).

## 6. Tests

### 6.1 QEMU selftests

Written first, red on the pre-change commit or by mutation:

- **Description validation and resolution:** a `vdd-supply-node` entry
  resolves; an unregistered `(binding, supply)` pair is not served; a property
  from a non-embedded source is `rejected: not embedded`; a target that already
  has `vdd-supply` shadows it; two entries for the same node reject the
  property; a path to the target itself, to a disabled node, to a node outside
  the provider classes, to a node whose range does not cover 1.8 V to 1.9 V, to
  an always-on or boot-on regulator, and to a rail another enabled node with a
  matching driver references, is each rejected with its reason; a reference
  from a node with no matching driver does not count.
- **Regulator core:** `regulator_get_optional(dev, "vdd")` on a node without
  `vdd-supply` returns the described regulator; without a description it still
  returns `ENODEV`; a described regulator that has not registered defers, and
  the property shows `pending`, then `bound` once it registers.
- **Hall switch, with a fake regulator and a fake GPIO chip:**
  - probe calls only `regulator_get_optional()` among regulator functions;
  - the worker requests 1.8 V to 1.9 V, enables, and reads only after 150 ms;
  - `SW_LID` stays open and the interrupt off until then;
  - an `enable` error keeps it open with the interrupt off and retries with
    backoff 1, 2, 4 s, logging once per distinct error;
  - every probe failure after the get puts the regulator (open count back to
    its value before probe), with no disable;
  - remove during `settling`, during `retry`, and in `live` each joins the
    worker and leaves the regulator's use count and open count as before
    probe;
  - a fake regulator whose enable takes 50 ms and holds its lock delays a
    second consumer of another regulator by nothing and a second consumer of
    the same regulator (live-DT shared, not described) by at most that time;
  - no supply: today's behaviour unchanged (existing lid-switch suite).

### 6.2 On the device

RAM boots after review and merge:

- the description resolves and `Info` lists `vdd-supply-node` as `bound`;
- after power-up, the line sampled every millisecond for 300 ms with the lid
  open, five boots. **Pass:** the latest settle time `t` satisfies
  `1.5 × t ≤ 150 ms`. Otherwise the wait becomes `1.5 × t` rounded up to 10 ms
  and this test is repeated; the wait is never shortened below 150 ms;
- a person opens and closes the lid several times: `SW_LID` follows each
  change and the IRQ count rises;
- LDOG2's `State` shows one user while bound and none after an unbind.

## 7. Files

- `docs/design/machine-description.md`: rule in §4.4, row in §8, sentence in
  §5.3.
- `docs/design/lid-switch-binding.md`: `vdd-supply`, `auxiliaryos,vdd-microvolt`,
  the open-until-powered rule.
- `kernel/firmware/machine/`: validation, provider rules,
  `machine_description_supply()` and its status.
- `kernel/drivers/power/regulator/core/core.c`: fallback in `lookup_supply_node()`.
- `kernel/drivers/interaction/input/button/gpio-keys.c`: supply handling.
- `data/machine/retroid-pocket-duo.dts`: the `lid` entry.
- Selftests under `kernel/tests/`.

## 8. Open items and premises

- **Item 23, intermittent boot stall.** It happens without any diagnostic
  code: of four consecutive RAM boots of `423a6bbdc` (the merged gamepad and
  lid switch, no diagnostics, no hook), the fourth stalled with the same
  signature as r4 and r8 (USB gadget up at 17 s, no ADB until the 300 s
  timeout); the series stopped there by rule. Across all of this device's RAM
  boots on 2026-11-30, 3 of 14 stalled (r4, r8, base4). Tracked with the
  display-console/bootlogo flake. This design does not depend on it, and its
  device tests count a stall as a stall, not as a hall result, rerunning the
  boot once.
- **Unknown part.** The timing is the reference part's; section 6.2 measures it.
- **Rail mapping inferred.** LDOG2 is established by r7; the DSP string order
  is supporting evidence only.

## Appendix A. Review of revision 1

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

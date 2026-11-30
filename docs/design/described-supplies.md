# Described supplies, and a powered hall switch

Design date: 2026-11-30. Source baseline: `2ea5cc788` (`feat/qcs7790-smp2p`).
Status: revision 4, for review by two non-author model families. Revisions 1
(`5202234ad`), 2 (`a8e96e79f`) and 3 (`c524e5ff8`) were reviewed by DeepSeek V4
Flash and Tencent HY4; appendices A to C list each finding and where it is
answered. Nothing is implemented;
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
4. **The hall switch powers its sensor from its own thread, off the boot
   path, under a 2 s deadline**, and registers its input device only once the
   sensor's output is valid. Nothing assumes a regulator call returns: a stuck
   call leaves the switch `failed`, a remove that cannot wait for the thread
   returns `EBUSY` and frees nothing, and a later remove finishes (section 5).
   A call stuck inside RPMh itself is an RPMh-layer fault, outside this design
   (section 5.6).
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

### 5.2 The supply's object, state and resource flags

A hall key with a supply has one `hall_supply` object in the driver data. It
holds the regulator handle, a spinlock, the state, a set of resource flags and
the deadline timer. **Only a remove that succeeds frees it**; the power-up
thread never frees anything (section 5.5).

State, changed only under the object's lock, each change one check-and-set:

| State | Entered by | Meaning |
|---|---|---|
| `held` | probe | handle held, thread not started |
| `powering` | probe, as it starts the thread | `set_voltage`, then `enable`, in progress |
| `settling` | thread, after `enable` returned 0 | waiting 150 ms |
| `publishing` | thread, from `settling` only, if not `stopping` | registering the input device, starting the worker, enabling the interrupt |
| `live` | thread, from `publishing` | the switch reports the line |
| `failed` | the deadline timer, from `powering` or `settling` only; the thread, from `publishing` on a registration error | the switch never went live |

The timer and the thread race only through these check-and-sets: the timer
fails the switch only from `powering` or `settling`, and the thread claims
`publishing` only from `settling`. Whichever changes the state first wins;
the other sees the new state and backs off. A switch the timer failed never
registers an input device, and a switch that claimed `publishing` is never
failed by the timer.

Resource flags, set when a resource is created and cleared when it is
released, under the same lock: `supply_enabled` (only after `enable` returned
0, including a late return after the deadline), `input_registered`,
`worker_started`, `irq_enabled`, `thread_done` (the thread has exited) and
`leaked` (a remove timed out waiting for the thread). `stopping` is set by
remove. Cleanup acts on these flags, never on a snapshot of the state. The
handle pointer is cleared when it is put, so it is put once.

### 5.3 Driver behaviour

In probe, which is on the synchronous boot path (`driver_scan_all()`,
`kernel/main.c:396`):

1. `regulator_get_optional(dev, "vdd")`: the only regulator call in probe; it
   takes `regulator_lock` (a spinlock) and the rdev's lock for a list insert,
   never an RPMh request. `ENODEV`: no supply, today's path. `EPROBE_DEFER`:
   defer. Another error: fail the probe.
2. Request the GPIO and pinctrl as today. Create `hall_supply`, start its
   **power-up thread** (its own kernel task, not the gpio-keys worker and not a
   shared workqueue), arm the **start deadline**, and return. The input
   device is not registered yet.

The power-up thread:

1. `regulator_set_voltage(1.8 V, 1.9 V)`, then `regulator_enable()`. On a
   return of 0, set `supply_enabled`; if the state is still `powering`, move it
   to `settling`. A call that returns an error is retried after 200 ms while
   the state is `powering` and not `stopping`.
2. Wait 150 ms (5.3.1), checking `stopping` and the state every 10 ms.
3. Claim `publishing` (from `settling`, not `stopping`). Then read the line,
   register the input device with that state, start the gpio-keys worker,
   enable the interrupt and rescan once, as today, setting each resource flag
   as it goes; then `live`. A registration error rolls back what was created,
   by its flag, and sets `failed`.
4. In every other outcome (the state is `failed`, or `stopping` is set, when
   a call returns or a check runs): if `supply_enabled`, disable the supply;
   if that returned 0, clear `supply_enabled` and put the handle. If the
   disable fails, keep the handle and `supply_enabled` for remove to retry.
5. Set `thread_done`, wake remove's wait queue, exit. The thread frees nothing.

**Start deadline: 2 s**, a kernel timer armed in probe. Its handler takes the
lock, moves `powering` or `settling` to `failed` (and does nothing in any
other state), and logs a WARN naming the step the thread is in. A `failed`
switch has no input device, so nothing reads a stale or clamped state. 2 s is
the 150 ms settle wait, the observed worst regulator call (124 ms, r10) with a
wide margin, and the 200 ms retries; it is a property of the driver, not of
the machine.

Lock discipline of the thread: it holds the object's lock only for a
check-and-set or a flag change, never across a call, and calls no regulator
function while holding any lock. The only locks taken on its behalf are the
regulator core's `regulator_lock`, the rdev's `lock` and the RPMh regulator
driver's `rpmh_downstream_data.lock`
(`qcom-rpmh-regulator/downstream-requests.c:80`), each inside one call, as
for every consumer.

On remove (the callback, which the device core retries; see 5.5):

1. Set `stopping`. Cancel the deadline timer with `ktimer_cancel()`, which
   also waits for a running handler to finish (`kernel/task/ktimer.c`).
2. By flag: disable the interrupt, stop the gpio-keys worker, unregister the
   input device. Every step runs; the first error is remembered. This replaces
   today's `gpio_keys_cleanup()`, which returns at the first failure
   (`gpio-keys.c:320-331`).
3. If `thread_done` is not set: if `leaked` is not set yet, wait for it at most
   3 s (`wait_queue_wait_guarded_uninterruptible_timeout()`); if it is still
   not set, set `leaked`, log a WARN once, and return `EBUSY`. If `leaked` was
   already set, return `EBUSY` at once. In both cases nothing else is touched.
4. Once `thread_done` is set: if the handle is still held, disable it if
   `supply_enabled` (an error here returns `EIO` and keeps everything, to be
   retried by the next remove), then put it. Release the GPIO, free
   `hall_supply` and the driver data, and return the first error of step 2,
   or 0.

On a probe failure after the thread started, the same steps run from the
probe's unwind; if step 3 or 4 does not complete, the probe sets
`dev->remove_pending`, as gpio-keys already does when its cleanup fails
(`gpio-keys.c:432`), and returns its error. The device core then keeps the
device's ownership (`driver.c:539-545`: a failed probe with `remove_pending`
becomes `DEVICE_FAILED` with ownership retained), and the retried remove
finishes the job.

#### 5.3.1 Settle wait

150 ms, checking `stopping` and the state every 10 ms. The datasheet gives the
period `Tp` as 50 ms typical, 100 ms maximum, and states "After applying power
supply, it takes one cycle of period (TP) to become definite output" (ROHM
No.10045EGT02, 2011.12 Rev.G, page 8, BU52053NVX table, note ※22; startup time
48 µs, page 22). 150 ms is the maximum period plus half of it. The device test
(section 6.2) can lengthen it, never shorten it.

#### 5.3.2 Releasing the handle: a planned regulator core change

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
consumer can object to: their own requests were already in force. Until that
change is merged, this design is not implemented.

### 5.4 Suspend

One policy: **while the switch is `live`, its supply stays on in every power
state, including any future system suspend.** It is turned off only when the
switch leaves `live` through remove, or when a switch that never went live
releases it (`failed`, 5.3 step 4). The sensor draws 5 µA typical, 8 µA
maximum (page 8), so there is nothing to save, and the lid must be able to wake
the device whether or not the node has `wakeup-source` (the handheld's node
does not; Android arms the line for wake regardless, `irq_set_irq_wake` in
`hall_switch.ko`). Arming the interrupt for wake, and rescanning on resume,
belong to the suspend design; this design only guarantees that the sensor is
powered when that design needs it.

### 5.5 A thread that outlives a remove

- **`leaked` is terminal for its thread.** Once set it is never cleared. Every
  remove while the thread has not finished returns `EBUSY` at once, touches no
  data and changes no count. When the thread finishes it sets `thread_done`
  and releases only the supply (5.3, thread step 4); the next remove frees the
  object and the driver data and succeeds.
- **The device core keeps the data.** A remove callback that returns an error
  leaves the device bound with `remove_pending`, and a later unbind calls the
  remove callback again (`driver.c`, `driver_call_remove_impl()`: the retry
  status of a started device is `DEVICE_STARTED`), so `dev->data` stays valid
  until the remove that succeeds.
- **At most one leaked thread per device.** A device with `remove_pending`
  refuses probe (`driver.c:435`), and `Reprobe` runs remove first, which
  returns `EBUSY`; so no second power-up thread starts until the first has
  finished and a remove has succeeded. With one hall switch per machine, that
  is one thread at most.
- If the call never returns, the thread, its stack, the handle, the GPIO and
  the driver data stay allocated and the device stays bound with
  `remove_pending`; that is the cost, and it is visible (`leaked` in the
  driver's status, the WARN).

### 5.6 What a call that never returns can hold up

The design does not assume every regulator call returns. Its isolation has a
stated boundary:

- **What the hall switch guarantees:** the power-up is not on the boot path;
  the thread holds none of its own locks across a call; the switch is `failed`
  at 2 s; remove returns within 3 s and never frees what the thread may touch
  (5.3, 5.5).
- **Where that isolation ends: inside the regulator core and RPMh.** A call in
  progress holds the rail's rdev lock and the RPMh regulator's
  `rpmh_downstream_data.lock`, and may hold a TCS. RPMh bounds its own waits:
  `rpmh_send_active()` returns `EBUSY` at once when no TCS is free or a command
  for the same resource is in flight (`kernel/drivers/soc/qcom/rpmh-rsc/core.c:333-376`),
  and `rpmh_wait_for_tcs()` polls at most 10 ms before returning `ETIMEDOUT`
  (`core.c:293-305`; iteration-bounded before the timer is up). A call stuck
  beyond those bounds means RPMh or its hardware has stopped answering, which
  affects every RPMh consumer whoever asked first. **That is an RPMh-layer
  fault and outside this design**; it is accepted as a known residual risk.
- **Within the boundary, while a call is stuck:** other consumers of the same
  rail: none, by the exclusive rule (3.5); the rail's parent supply: none, by
  the no-parent-supply rule (3.5); readers of the rail's bus `State`, which
  take its rdev lock: they wait until the call returns; other RPMh requests: a
  TCS the call holds is busy, so they use another or get `EBUSY`, and never
  wait for it. The deadline WARN names the stuck step, so an `EBUSY` elsewhere
  can be traced to it.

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
  - probe calls only `regulator_get_optional()` among regulator functions and
    returns before the thread's first call;
  - the thread requests 1.8 V to 1.9 V, enables, reads only after 150 ms, and
    only then registers the input device and enables the interrupt;
  - an `enable` error is retried every 200 ms and, still failing at 2 s, leaves
    the switch `failed` with no input device and the supply released;
  - **a fake `enable` that never returns** (it blocks on a test gate):
    probe returns; another device's probe that runs after it completes; a
    second consumer of a different fake regulator enables and disables
    normally; at 2 s the switch is `failed` with a WARN and has no input
    device; an unbind returns `EBUSY` within 3 s with `leaked` set; a second
    and third unbind, and a `Reprobe`, while the gate is closed return `EBUSY`
    at once without waiting and without changing any count; a probe is
    refused (`remove_pending`); opening the gate lets the thread, seeing
    `failed`, disable and put the supply and set `thread_done` without freeing
    anything; the next unbind then succeeds, and the regulator's open and use
    counts return to their values before probe; a `Reprobe` after that powers
    the switch up normally;
  - the gate opened after the deadline with `enable` returning 0: the late
    success sets `supply_enabled`, and the thread disables it (counts match);
  - a fake `disable` that fails in the thread: the handle is kept with
    `supply_enabled`, the next unbind retries the disable and returns `EIO`
    while it keeps failing, then succeeds once it works;
  - **timer and thread at the boundary**, using a test hook that holds the
    thread at the instant before its `publishing` claim while the timer fires,
    and the reverse (the timer handler held at its check-and-set while the
    thread claims): exactly one wins in each order; when the timer wins no input
    device is ever registered; when the thread wins the switch goes `live` and
    the timer does nothing;
  - **remove before the deadline**: an unbind 300 ms after probe, with the
    switch `live`, cancels the timer (`ktimer_cancel()` returns, the handler has
    not run and never runs afterwards) and frees the object; an unbind during
    `settling` likewise, with no input device left registered;
  - every probe failure after the get, including a failure to start the
    thread, puts the regulator exactly once;
  - remove in `held`, `powering`, `settling`, `publishing` and `live` each
    leaves open and use counts as before probe, with no double put, and acts
    on the resource flags (a remove during `publishing` unregisters exactly
    what had been registered);
  - cleanup with a failing IRQ unregister, and with a failing input
    unregister, still releases the supply;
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

(Kept as written for revision 3. Its reference-counted hand-off of the release
to the thread is replaced in revision 4; see appendix C.)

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

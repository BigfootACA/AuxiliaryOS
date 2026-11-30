# Input devices that lie on a panel

Design date: 2026-11-30. Source baseline: `feat/qcs7790-smp2p` 8b15d1fd2.

Status: design for review by two non-author model families.

- Revision 2 answered review round 1 (appendix A).
- Revision 3 answered round 2 (appendix B).
- Revision 4 answered round 3 (appendix C).
- Revision 5 answered round 4 (appendix D).
- Revision 6 answered round 5 (appendix E).
- Revision 7 answered round 6 (appendix F).
- Revision 8 answered round 7 (appendix G).
- Revision 9 answers round 8 (appendix H).
- A prototype runs on `test/qcs7790-touch` only to measure the hardware.
- The series lands only after this document is final, including the
  measurement that settles section 5's vendor axis properties.

## 1. Purpose

A machine with two screens has a touchscreen on each. Today every direct input
device (a touchscreen) is routed to the first output unless a client binds it,
so the second screen's touches land on the first. This design:

- routes a device that lies on a panel to the output that shows that panel,
  from facts the DT already states;
- maps its points through the panel's hardware mirror and the output's
  rotation;
- publishes the binding on the bus;
- brings up the downstream FocalTech controllers of the first such machine.

## 2. Facts

- **Touch nodes name their panel.** Downstream touch nodes have
  `panel = <&panel_node>`; the novatek driver already follows it for power
  sequencing.
- **The display side knows its panel node.**
  - A mainline `display_panel` has a device with a DT node.
  - The Qualcomm downstream DSI driver resolves `d->downstream_panel`.
  - From that panel's `qcom,mdss-dsi-panel-orientation` (`"180"`, `"hflip"`,
    `"vflip"`), the DSI driver makes the plane mirror the scanout
    (`downstream_flip_h/v`). The display core cannot see that mirror today.
- **The first machine:**
  - `focaltech,fts_ts` names the 1080x1920 panel of DSI 0, which has
    orientation `"180"`; its node also has the vendor property
    `focaltech,swap-x = <1>`.
  - `focaltech,fts_ts_sec` names the 1280x960 panel of DSI 1.
  - Both chips read IC ID 0x54/0x52 at registers 0xa3/0x9f.
  - The second node's pinctrl states are named `pmx_sec_ts_*`.
- **Measured with the prototype:** both controllers probe. With both outputs
  present, the first binds to `/kernel/window/0` and the second to
  `/kernel/window/1`.

## 3. Binding and routing

Each direct input source keeps two separate things, under the window input
layer's lock: where it should go (its binding), and where its frames go now
(its routing).

### 3.1 Binding: where the source should go

`source` says what decides the target:

| `source` | Set when | Target |
|---|---|---|
| `none` | the DT node has no `panel` property | the first output, as today |
| `invalid` | the DT node has a `panel` property that does not resolve; a warning names the device | none |
| `panel` | the `panel` phandle resolves | the output whose panel is that node, while one exists |
| `client` | a client called `BindInput` | the output it chose |

- **Client bindings.** A client binding lasts until `UnbindInput`, or until its
  output is removed. Either way the source returns to its DT-derived value
  (`none`, `invalid` or `panel`). After a removal the client must bind again;
  the binding never silently moves to another output.
- **Precedence.** A panel binding never replaces a client binding while that
  client binding lasts.
- **Matching.** An output matches a panel when `display_get_panel()` returns
  the same tree and node offset as the device's `input_dev.panel_fdt` and
  `panel_node`.
  - `input_register_device()` fills those from the device's DT `panel` phandle.
  - `display_connector.panel` carries the panel node from the display driver to
    `display_device.panel`.

### 3.2 Routing: where frames go now

- **`current`** is the output that frames go to now, or none.
- **`down`** counts the contacts that the input worker has delivered as down to
  `current` and not yet delivered as up.

| Condition | Frames |
|---|---|
| no target, `down` is 0 | dropped, never sent to another screen; shown as `waiting` |
| `current` is the target | go to `current` |
| target changed and `down > 0` | keep going to `current` until `down` reaches 0, then `current` becomes the target; shown as `pending` |

- **Outputs are named by identity, not bare index.**
  - The window registry gains an output `serial`: a 64-bit counter taken when
    a window output object is created and never reused. A reused index
    therefore has a new serial.
  - This is not the display's `generation`, which changes with every mode
    change and rotation and stays as it is.
  - Each output is recorded as `{index, serial}`. Before any switch, the worker
    checks that this pair still exists.
  - The panel target is recomputed whenever an output is added or removed.
- **`down` always returns to 0.** It is decremented only when the worker
  delivers a release to `current`. It is reset to 0 in four cases:
  - **`current` is removed.** Its seat releases the contacts, as today, and
    `current` becomes none. The removal is also a reset (below), so frames
    queued for the removed output never reach the next target.
  - **The source loses events** (a full frame queue, a suppressed frame, or a
    `SYN_DROPPED`). The worker delivers a release of every contact still down
    to `current`, so no seat keeps a stuck touch.
  - **The device is removed.** Its seats release its contacts.
  - **The source is grabbed** by an input client. Events dispatched after
    the grab begins go to the grabber and never reach an output, so the
    contacts are cancelled on `current`.
- **The grab boundary.** One rule holds everywhere in this document:
  - A grab excludes from every output the events that the input core
    dispatches after the grab's transition.
  - It does not promise that no output sees anything once the grab call
    returns. At most one frame dispatched before the transition may still
    finish delivery afterwards, followed by its synthetic releases (the
    linearisation point below).
  - The grabber never receives that frame.

  So a `pending` state always completes, or ends when `current` goes away.
- **How a reset reaches the worker: epochs.** A reset never depends on the
  frame queue, which may be the thing that is full.
  - Each source has an `epoch` counter beside its queue. Every queued frame is
    stamped with two values:
    - the epoch current at enqueue;
    - the device's `grab_seq` that the input core sampled when it dispatched
      the frame's first event.

    The input core already samples `dev->grab` in `input_dispatch_event()` and
    calls handlers outside its locks. It now samples `grab_seq` at the same
    point and passes it to the handler with the event.
  - A reset increments `epoch`, under the input lock, and always wakes the
    worker, even when no frame was queued. Resets come from the enqueue path (a
    full queue, a suppressed frame or a `SYN_DROPPED`), from a grab change,
    from removal of `current` and from device removal.
  - The worker keeps the last epoch it has handled. When the source's epoch is
    newer, it does this before delivering any frame:
    1. Deliver a release of every contact in `down` to `current`.
    2. Set `down` to 0.
    3. Drop the queued frames stamped with an older epoch.
    4. Apply a pending target.
  - Frames queued after the reset carry the new epoch and are delivered, so a
    finger that lands between the reset and the worker is kept. Several resets
    before the worker runs collapse into one.
  - **The delivery barrier.**
    - Only the worker delivers events and applies resets, and it does both one
      frame at a time, so the two never run concurrently.
    - After taking a frame off the queue and acquiring its target, the worker
      reads the source's `epoch` and `blocked` again under
      `window_input_lock`.
    - The worker drops the frame, and handles the reset first, in three cases:
      - the epoch is newer than the frame's epoch stamp;
      - the frame's `grab_seq` stamp is older than the last `grab_seq` the
        source handled, so the event was dispatched before a grab change
        that the window layer has seen, even if it was enqueued after;
      - the source is blocked.

      Otherwise it delivers the whole frame.
    - **The check is the linearisation point.** The worker drops
      `window_input_lock` after the check and routes the frame's events
      without it. A grab change recorded after the check takes effect from the
      next frame. A frame that passed the check counts as input from before
      that change, is delivered whole, and is followed by the change's
      synthetic releases.
    - `grab_changed` never waits for a delivery. It only records the change
      and wakes the worker, and the worker applies it at a frame boundary.
    - **The delivered state belongs to its output.** After a delivery the
      worker records `down` (the contacts the seat received) for the output
      the frame went to, identified by index and serial, and only while
      `current` is still that output.
      - A grab or reset that arrived during the delivery leaves `current`
        unchanged, so the state is recorded and that reset, applied next,
        releases those contacts on that output.
      - An output removed during the delivery is no longer `current`. Its seat
        released the contacts, so nothing is recorded, and the state of
        another output is never overwritten.
- **Grabs are visible to the window layer.** Today a grab simply stops calling
  the window input handler; this design adds a notification with a defined
  contract.
  - **One transition function.** Every change of `dev->grab` goes through one
    core function:
    - `input_grab_device()`;
    - `input_release_device()`;
    - the implicit release when the grabbing handler is unregistered;
    - device unregistration.
    It increments a per-device `grab_seq`.
  - **Who is told.** The core calls the new optional
    `grab_changed(dev, seq, grabbed, lost)` of every handler connected to that
    device (the ones whose `match` accepted it), including the grabber.
  - **Edges in order, with their own state.**
    - The transition function records `{seq, grabbed}` under `dev->event_lock`
      in a per-device ring of 8 preallocated entries. `grabbed` is true when
      the new owner is a handler, and it is the state of that edge, not
      whatever the state is when the callback runs.
    - After releasing the core locks, the caller drains the ring. A per-device
      `notifying` flag, read and written only under `dev->event_lock`, lets
      one caller at a time drain.
      - **Claiming.** In the same `dev->event_lock` section that records its
        entry, a caller sets `notifying` if it is clear, and becomes the
        drainer. If it is already set, the caller leaves its entry and
        returns.
      - **Draining.** The drainer takes the oldest entry under
        `dev->event_lock`, releases the lock, makes the callbacks and repeats.
      - **Finishing.** The final empty check and the clearing of `notifying`
        happen in the same `dev->event_lock` section. An entry is therefore
        either seen by that check, or recorded after `notifying` is clear, by
        a caller that then becomes the drainer. No entry can be left without
        a drainer.
    - Callbacks are therefore made one at a time per device, in `seq` order,
      each with its own edge.
    - When the ring is full, the oldest undelivered entry is dropped, and the
      next callback reports the number dropped in `lost`. It is still a
      reset, so contacts are never left down.
  - **Context.** The core calls it after releasing both `input_lock` and
    `dev->event_lock`, synchronously in the caller of the transition.
    - That caller may still hold its own spinlocks; evdev holds
      `evdev_device.lock` around grab and release. So `grab_changed` must not
      sleep.
    - It may take only spinlocks that are never held while calling into the
      input core or evdev. It must not grab or release a device.
    - The window layer's callback takes only `window_input_lock`, a spinlock.
      Nothing holding it calls into the input core or evdev, so the lock order
      is caller lock → `window_input_lock`, with no inversion.
  - **Every edge is a reset.** For each callback the window layer increments
    the source's epoch, which is a reset, and sets `blocked` from the edge's
    `grabbed`. A grab that began and ended before the worker ran therefore
    still cancels the contacts, whose releases went to the grabber. A reset
    while nothing is down is harmless.
  - **The window layer's response.**
    - Its callback, under `window_input_lock`, increments the epoch, sets
      `blocked` from the edge (true when another handler holds the grab) and
      wakes the worker.
    - It wakes the worker on every change, including an unblock, so the
      synthetic releases are delivered at once, not at the next frame.
    - The worker handles that reset before any frame queued after the unblock;
      the next touch then starts from `down` = 0.
  - **What the property shows.**
    - `InputBindings.grabbed` is the state the worker last applied.
    - It follows the grab boundary above: after the worker publishes
      `grabbed: true`, no frame checked later reaches an output. One frame that
      passed its check just before may still finish.
  - **Publishing every edge.** `grab_changed` cannot sleep, and
    `ipcbus_kproperty_set()` can.
    - So the callback does not publish. It appends `{seq, grabbed}` to a
      per-source ring of 8 preallocated entries, under `window_input_lock`.
      Callbacks arrive in `seq` order, so the ring is in `seq` order.
    - The worker, in task context, takes the entries in order. For each one it
      applies the reset and publishes one `InputBindings` change, so a grab
      and its release are two notifications even when the worker runs once.
    - A full ring drops its oldest entry. The drop is counted, together with
      the core's `lost`, in `InputBindings.dropped_grab_edges` (section 6). The
      reset is still applied, because every edge is a reset.
- **One rule for every change.** `BindInput`, `UnbindInput`, outputs appearing
  and outputs going away all change only the target. The routing rule above
  then applies the same way to each, contacts down or not.
- **Logging.** Each change of source, target or `current` is logged once at
  INFO, naming the device by its DT path.

## 4. Coordinates: controller, panel, scanout, logical

A touch point goes through three fixed steps, in this order:

1. **Controller to panel.** The driver reports in the panel's own scan
   coordinates: x along a scan line, y across lines. This step applies the
   standard `touchscreen-inverted-x/y` and `touchscreen-swapped-x-y`
   properties. Vendor axis properties are handled in section 5.
2. **Panel to scanout.** `W` and `H` are the scanout's width and height (the
   mode, as the panel scans it); they are never the logical size. When the
   plane mirrors the scanout onto the panel, the scanout pixel shown at panel
   point (px, py) is the mirrored one:
   - under a horizontal mirror, x becomes `W-1-px`;
   - under a vertical mirror, y becomes `H-1-py`;
   - a `"180"` orientation is both mirrors.
3. **Scanout to logical.** Apply the inverse of the output's composition
   rotation, as the seat already does.

The order is fixed because the mirror happens after composition, in the plane.
A rotated and mirrored output therefore needs no extra rule.

**Where the mirror lives.**

- `display_connector` gains `mirror_x` and `mirror_y`.
- The DSI driver sets them from `downstream_flip_h/v` when it fills the
  connector's panel facts.
- `display_output_*` copies them into `display_device` together with the
  physical size, rotation and panel.
- `display_device_init()` preserves them the same way, so a mode change or a
  rotation override keeps them.
- The seat reads them with `display_get_scanout_mirror()`.

## 5. FocalTech downstream nodes

- **Compatibles.** `focaltech,fts_ts` and `focaltech,fts_ts_sec` use the
  existing prefixed FocalTech protocol (`focaltech,*` properties).
- **Frame variant.**
  - The existing parser reads the standard layout: register 0, a 3-byte header,
    6 bytes per contact, 12-bit X/Y, and an explicit up.
  - It rejects any frame whose header count, slot IDs or events do not
    validate.
  - It binds only to chips that read 0x54/0x52 or 0x87/0x19.
  - Other variants (EDT M06 and its checksum layout) report other IDs and stay
    unsupported (ENODEV). A mismatched chip therefore fails at probe rather
    than parsing garbage.
  - Recorded frames from both controllers of the first machine become positive
    parser fixtures. Malformed frames with the same ID, and M06-shaped frames,
    become negative ones (section 7).
- **Pinctrl.** The driver does not name states in code. It selects the one entry
  of the node's `pinctrl-names` that ends in `_active` (`pmx_ts_active`,
  `pmx_sec_ts_active`, ...). More than one such entry is a probe error; with
  none, it falls back to `default`.
- **Vendor axis properties.** The meaning of `focaltech,swap-x/y` (a mirror, an
  exchange, or a correction for the panel orientation) is not documented, so
  the driver does not interpret them until they are measured.
  - The person test of section 7 records the raw controller corners of each
    panel and decides the mapping.
  - This document is amended with the result before the series lands.
  - Until then, the prototype ignores these properties.

## 6. Bus interface

The bus interface follows the ipcbus rules: properties are state, methods are
actions, and a property watch is the only notification of a state change.
Everything below is on `/kernel/window`.

- **`InputBindings`** is a read-only, watchable property with one entry per
  direct input source:

  ```
  {input: <id of /kernel/input/<id>>, phys: <DT path>, panel: <DT path or null>,
   source: "none"|"invalid"|"panel"|"client",
   target_output: <output or null>, current_output: <output or null>,
   down: <contacts down on current_output>, grabbed: <bool>,
   dropped_grab_edges: <u64>}
  output = {index: <index>, serial: <window output serial>}
  ```

  `dropped_grab_edges` counts grab edges that got no notification of their
  own: those dropped from the core's or the window layer's ring. It is per
  entry and cumulative since the source appeared, and it is never reset. A
  watcher that sees it grow knows that some edges were merged; the final
  `grabbed` is still correct.

  `waiting` and `pending` are derived, not stored:
  - `waiting` means `target_output` is null and `down` is 0;
  - `pending` means `current_output != target_output` while `down > 0`.

  A reader that joins late gets the whole picture from one read.
  `/kernel/window Outputs` entries gain the same `serial`, next to the display
  `generation` they already carry, so a reader can tell a reused index apart.
- **`BindInput {input, output: {index, serial}}`** sets a client binding and
  returns the new entry. Calling it again replaces the binding. It fails with:
  - `ENODEV` for an unknown input or index;
  - `ESTALE` when the index now names an output with another serial, so a
    caller acting on an old snapshot never binds to a different screen; a mode
    change or rotation of the same output does not cause `ESTALE`;
  - `EINVAL` for a source that is not direct.
- **`UnbindInput {input}`** ends a client binding and returns the new entry. It
  fails with `ENOENT` when there is no client binding.
- **Permissions.** Both methods are root only (`WINDOW_BUS_OWNER_MODE`, 0700),
  like the other `/kernel/window` management methods. Their caller is
  desktop-session.
- **Device names.** Touch devices get distinct identities: `phys` is the
  device's DT path. Today both FocalTech devices report `input/ts`.

## 7. Tests

### 7.1 QEMU selftests

These run on the video selftest fixtures: two fake outputs whose panels are
nodes of a fake FDT, and fake touch devices. (The user left running them to my
judgement; they run, because this is hardware-independent generic code.)

- **Order and absence.**
  - Every order of device and output registration ends bound.
  - A device whose output does not exist is `waiting` and drops its frames.
  - An invalid `panel` phandle warns once and drops frames.
- **Outputs coming and going.**
  - A bound output removed and added again: bound, then waiting, then bound.
  - A reused index with a different identity is not taken for the old output.
- **Changes while a finger is down.**
  - An output added mid-touch: frames keep going to `current` through the
    release, then switch.
  - A release that was queued but not yet delivered when the output appeared
    still reaches the old output.
  - `BindInput` and `UnbindInput` behave the same way mid-touch.
- **`down` returning to 0.**
  - The pending target is removed before the release.
  - `current` is removed during `pending`.
  - A lost release (full queue, `SYN_DROPPED`) completes `pending`, and the old
    seat gets a release, even with the queue full and the worker asleep.
  - The device is removed during `pending`.
  - A grab begins during `pending`: the contacts are cancelled on `current`,
    and after the grab ends the next touch goes to the target.
  - A grab begins and ends before the window callback runs: both edges are
    delivered in `seq` order, and the contacts are cancelled.
  - The drain handoff: a caller records an entry while the drainer is between
    its last callback and its final empty check. The entry is delivered,
    either by that drainer or by the caller, which finds `notifying` clear.
  - With no frame arriving after an unblock, the worker still delivers the
    synthetic releases.
  - A grab recorded after a frame is dequeued but before its check: that
    frame is dropped.
  - A grab recorded after the check: that frame finishes (the grab boundary),
    then its synthetic releases follow.
  - Grab and release callbacks race on two CPUs: the window layer receives
    `{21, true}` and then `{22, false}`, and publishes `true` then `false`.
  - The window callback, called with a spinlock held as evdev does, never
    sleeps (run with the might-sleep check).
- **Client bindings.**
  - A client binding ends when its output is removed; the source then follows
    its panel binding again.
  - While a client binding lasts, an output appearing for its panel does not
    replace it.
  - `BindInput` with an old serial fails with `ESTALE` and changes nothing:
    an output is removed and another appears at the same index with a new
    serial.
  - The same output rotated or given a new mode keeps its serial; `BindInput`
    with that serial succeeds.
- **Coordinates and the mirror.**
  - The coordinate chain for all four rotations, with and without each mirror,
    against a written table using scanout `W`/`H`.
  - The mirror is kept across `display_device_init()`, a mode change and a
    rotation override.
- **Bus.** `InputBindings` contents after each step, and one property-watch
  notification per change, except for the edges counted in
  `dropped_grab_edges`.
  - A grab and its release made before the worker runs give two
    notifications, `true` then `false`.
  - Nine edges before the worker runs overflow the ring: one is dropped,
    `dropped_grab_edges` becomes 1, and the final `grabbed` matches the
    device.
- **Barrier stamps.**
  - Removing `current` with a DOWN still queued: the DOWN is dropped and
    never reaches the new target.
  - An event dispatched before a grab and enqueued after the grab and its
    release: dropped by its `grab_seq` stamp.
  - A grab recorded during a frame's delivery: that frame finishes. Frames
    queued before the grab and checked after it are dropped. Events
    dispatched after the grab never reach the window handler.
- **FocalTech parser.** The recorded frames are accepted; malformed frames with
  the same ID and M06-shaped frames are rejected.

### 7.2 On the device (RAM boot)

- Both controllers probe and bind as they do now, and `InputBindings` shows
  them.
- With a person on the device:
  - touch the four corners of each screen in each rotation, with a
    raw-coordinate view;
  - record the controller and logical points;
  - settle section 5's vendor axis properties;
  - confirm that every touch lands under the finger.

## 8. Open questions

- **Q1.** Is a DT `panel` phandle on an input node acceptable as the general
  rule? Mainline has no such binding for touchscreens; it uses `panel` for panel
  followers. This design keeps it, because the downstream DT states it and
  nothing else does.
- **Q2.** The vendor axis properties (section 5), to be decided by measurement.

## Appendix A. Review round 1 (DeepSeek V4 Flash and Tencent HY4, on `5ee39cf9f`)

Both reviews raised the same six findings.

| # | Finding | Change |
|---|---|---|
| 1 | No pending migration; `active_slots` is cleared at enqueue, not at delivery | A `pending` state; the switch happens in the worker after the release is delivered, counted by delivered contacts (3) |
| 2 | An absent output or a bad phandle silently falls back to the first screen | `waiting` and `invalid` drop frames; a bad phandle warns (3) |
| 3 | The hardware mirror from the panel orientation is not in the touch mapping | The scanout mirror becomes display state, with a fixed controller → panel → scanout → logical chain (4) |
| 4 | Vendor swap treated as invert; variants bounded by ID only; `pmx_sec_ts_active` hard-coded | Vendor axis properties are not interpreted until measured; variants are bounded by ID, strict frame validation and recorded fixtures; the pinctrl state is chosen from DT data (5) |
| 5 | The binding is only in the log; device identities are identical | An `InputBindings` property and `BindInput`/`UnbindInput` methods; `phys` is the DT path (6) |
| 6 | No QEMU selftests for a cross-subsystem state machine | QEMU selftests for every transition, the coordinate chain and the parser (7) |

## Appendix B. Review round 2 (DeepSeek V4 Flash must_fix=5, Tencent HY4 must_fix=6, on `98c282657`)

The overlapping findings are merged.

| # | Finding | Change |
|---|---|---|
| 1 | One state mixed routing with binding source; `client(n)` had no state for a removed output; `UnbindInput` mid-touch was unspecified | `source` (none, invalid, panel, client) is separate from routing (target, `current`, `down`). A client binding ends when its output is removed. Every change only moves the target, and one routing rule applies, contacts down or not (3) |
| 2 | Nothing returned `down` to 0 after a lost release or a removed output, so `pending` could hang | `down` is reset when `current` is removed, on lost events (with a synthesized release), on device removal and when the source is blocked (3) |
| 3 | A bare output index could be reused by a different output | Outputs are identified by index plus registry generation and checked before a switch (3) |
| 4 | Mirror lifecycle undefined; `W`/`H` ambiguous under rotation | The connector carries the mirror into `display_device`, and `display_device_init()` keeps it; `W`/`H` are the scanout size (4) |
| 5 | `InputBindingsChanged` channel duplicated a state notification | The channel is removed; the property watch is the only notification (6) |
| 6 | `pending` not readable by machine: current versus target | The entry carries `target_output`, `current_output` and `down`; `pending` is derived (6) |
| 7 | Method permissions and the input id were unspecified | Root only (`WINDOW_BUS_OWNER_MODE`); `input` is the `/kernel/input/<id>` number; error codes defined (6) |
| 8 | Test gaps for every case above, mirror re-init and negative parser frames | Added (7) |

## Appendix C. Review round 3 (Tencent HY4 must_fix=1, DeepSeek V4 Flash must_fix=2, on `85be68ff3`)

| # | Finding | Change |
|---|---|---|
| 1 | The bus still names outputs by bare index, so a stale `BindInput` can bind to a different screen | `InputBindings` and `BindInput` use `{index, generation}`, as `Outputs` does; a stale generation fails with `ESTALE` (6) |
| 2 | A lost release has no delivery path when the queue is full and the worker sleeps; a grab is invisible to the window layer | A per-source `reset` flag beside the queue always wakes the worker, which handles it before queued frames; the input core tells handlers when a grab begins and ends, and the window layer cancels contacts at the start (3) |
| - | Minor: waiting derivation, client-binding wording, tests for device removal and grab | Added (6, 7) |

## Appendix D. Review round 4 (Tencent HY4 must_fix=3, DeepSeek V4 Flash must_fix=4, on `7f12145be`)

| # | Finding | Change |
|---|---|---|
| 1 | "Generation" meant the display generation in `Outputs` (changes with mode and rotation), while the registry had no output-object generation | A new window output `serial`, never reused, used by `Outputs`, `InputBindings` and `BindInput`; rotation and mode changes do not cause `ESTALE` (3.2, 6) |
| 2 | A single reset flag cannot tell frames before the reset from frames after it | A per-source epoch; frames are stamped at enqueue; the worker drops only older epochs, and resets collapse (3.2) |
| 3 | Grab callback contract undefined: who is told, lock context, sleeping, ordering, implicit release on handler unregister, coherence with the property | One core transition function for every grab change, including implicit release and device removal; a per-device `grab_seq`; `grab_changed` sent to connected handlers after the core locks are released, in task context; stale sequences ignored; `grabbed` defined as authoritative for routing (3.2) |

## Appendix E. Review round 5 (Tencent HY4 must_fix=2, DeepSeek V4 Flash must_fix=3, on `d28e102b1`)

| # | Finding | Change |
|---|---|---|
| 1 | Test 7.1 still said "stale generation" | It tests an old serial at a reused index, and a rotation that keeps the serial (7.1) |
| 2 | An unblock did not wake the worker | Every grab change wakes the worker, so the releases are delivered at once (3.2) |
| 3 | A frame already dequeued could bypass the reset | The worker rechecks the epoch and `blocked` under `window_input_lock` after acquiring the target, and only the worker delivers and resets (3.2) |
| 4 | A grab edge is lost when notifications are reordered | Every newer `seq` is a reset; `blocked` follows the current owner (3.2) |
| 5 | "May sleep" was wrong: evdev calls grab with its spinlock held | `grab_changed` must not sleep and may only take spinlocks that are never held into the input core; the window callback takes only `window_input_lock` (3.2) |

## Appendix F. Review round 6 (Tencent HY4 must_fix=1, DeepSeek V4 Flash must_fix=3, on `9533b36d3`)

| # | Finding | Change |
|---|---|---|
| 1 | The barrier checks once and then routes without the lock, while "the whole frame is delivered" was promised | The check is defined as the linearisation point: a later grab change applies from the next frame; `grab_changed` never waits; the property text is corrected (3.2) |
| 2 | Removing `current` was not a reset, so queued frames reached the next target | Removing `current` is a reset (3.2, 7.1) |
| 3 | An event dispatched before a grab but enqueued after it carries the new epoch | Frames also carry the `grab_seq` sampled at dispatch, and older ones are dropped (3.2, 7.1) |
| 4 | A non-sleeping callback cannot publish the property, and coalescing loses edges | A preallocated ring of edges, published one by one by the worker, with an overflow count (3.2, 7.1) |

## Appendix G. Review round 7 (Tencent HY4 must_fix=1, DeepSeek V4 Flash must_fix=3, on `e79e8e9ed`)

| # | Finding | Change |
|---|---|---|
| 1 | Text contradicted the linearisation point ("while grabbed, frames reach no output"; a test that always drops the dequeued frame) | One grab boundary for the whole document: a grab excludes events dispatched after its transition; at most one earlier frame may finish. The text and tests now follow it (3.2, 7.1) |
| 2 | Reordered callbacks could read a later state for an earlier edge, or publish edges out of order | The core records each edge with its own state in a per-device ring and delivers callbacks one at a time in `seq` order, with a `lost` count (3.2) |
| 3 | `dropped_grab_edges` was missing from the schema, and the "one notification per change" contract was not qualified | Added to the `InputBindings` schema as a cumulative per-entry u64, with its meaning; the bus contract names the exception (6, 7.1) |

## Appendix H. Review round 8 (Tencent HY4 must_fix=0, DeepSeek V4 Flash must_fix=1, on `87b73dd4c`)

| # | Finding | Change |
|---|---|---|
| 1 | The drainer's final empty check and the clearing of `notifying` were not one critical section, so an entry could be left undelivered | `notifying` is read and written only under `dev->event_lock`; claiming happens with the entry's recording, and finishing does the empty check and the clear in one section; a handoff test (3.2, 7.1) |
| 2 | A test still spoke of reordered notifications | It now checks that both edges are delivered in `seq` order (7.1) |

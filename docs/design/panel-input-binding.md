# Input devices that lie on a panel

Design date: 2026-11-30. Source baseline: `feat/qcs7790-smp2p` 8b15d1fd2.
Status: design for review by two non-author model families. Revision 2 answers
review round 1 (appendix A). A prototype runs on `test/qcs7790-touch` only to
measure the hardware; the series lands only after this document is final.

## 1. Purpose

A machine with two screens has a touchscreen on each. Today every direct input
device (a touchscreen) is routed to the first output unless a client binds it,
so the second screen's touches land on the first. This design routes a device
that lies on a panel to the output that shows that panel, from facts the DT
already states; maps its points through the panel's hardware mirror and the
output's rotation; publishes the binding on the bus; and brings up the
downstream FocalTech controllers of the first such machine.

## 2. Facts

- Downstream touch nodes name their panel: `panel = <&panel_node>` (the novatek
  driver already follows it for power sequencing).
- The display side knows its panel node: a mainline `display_panel` has a device
  with a DT node; the Qualcomm downstream DSI driver resolves
  `d->downstream_panel`, and from its `qcom,mdss-dsi-panel-orientation`
  (`"180"`, `"hflip"`, `"vflip"`) it makes the plane mirror the scanout
  (`downstream_flip_h/v`). That mirror is invisible to the display core today.
- On the first machine: `focaltech,fts_ts` names the 1080x1920 panel of DSI 0
  (orientation `"180"`, vendor `focaltech,swap-x = <1>`); `focaltech,fts_ts_sec`
  names the 1280x960 panel of DSI 1. Both chips read IC ID 0x54/0x52 at
  registers 0xa3/0x9f. The second node's pinctrl states are `pmx_sec_ts_*`.
- Measured with the prototype: both controllers probe; with both outputs present
  the first binds to `/kernel/window/0` and the second to `/kernel/window/1`.

## 3. Binding state

Each direct input source has one binding state, kept by the window input layer
under its lock:

| State | Meaning | Where its frames go |
|---|---|---|
| `none` | its DT node has no `panel` property | as today: client binding, else the first output |
| `waiting` | its panel resolved, but no output shows that panel | dropped; never another screen |
| `invalid` | it has a `panel` property that does not resolve | dropped, and a warning at registration |
| `bound(n)` | output `n` shows its panel | output `n` |
| `pending(n)` | rebind to `n` requested while contacts are down | the current output, until they are delivered as released |
| `client(n)` | a client bound it with `BindInput` | output `n`; panel binding never overrides it |

- **Registration.** `input_register_device()` reads the device's DT `panel`
  phandle into `input_dev.panel_fdt/panel_node` and records whether the property
  was absent (`none`) or present but unresolvable (`invalid`, with a warning
  naming the device).
- **Matching.** An output matches when `display_get_panel()` returns the same
  tree and node offset. `display_connector.panel` carries the node from the
  display driver to `display_device.panel` (copied with the physical size and
  rotation, preserved by `display_device_init()`).
- **Transitions.**
  - A device that connects while its output exists, or an output that appears
    while its device is `waiting`, becomes `bound`.
  - An output that goes away turns its bound devices `waiting`; the removed
    seat releases their contacts as it does today.
  - A change of target while contacts are down becomes `pending`. The switch
    happens in the input worker, after it has delivered the frame that leaves
    no contact down to the current output. The prototype's mistake was to judge
    this from `active_slots`, which the enqueue path clears before delivery; the
    worker now keeps a separate count of contacts it has delivered as down per
    source, and only that count decides.
  - `BindInput` sets `client(n)` (through `pending` if contacts are down);
    `UnbindInput` returns the device to panel binding.
- Each transition is logged once at INFO, naming the device by its DT path.

## 4. Coordinates: controller, panel, scanout, logical

A touch point goes through three fixed steps, in this order:

1. **Controller to panel.** The driver reports in the panel's own scan
   coordinates (x along a scan line, y across lines), after the standard
   `touchscreen-inverted-x/y` and `touchscreen-swapped-x-y` properties. Vendor
   axis properties are handled in section 5.
2. **Panel to scanout.** When the plane mirrors the scanout onto the panel, the
   scanout pixel shown at panel point (px, py) is the mirrored one: x becomes
   `W-1-px` under a horizontal mirror, y becomes `H-1-py` under a vertical one
   (a `"180"` orientation is both). `display_device` gains the mirror the driver
   programs, read with `display_get_scanout_mirror()`; the DSI driver sets it
   from `downstream_flip_h/v`.
3. **Scanout to logical.** The inverse of the output's composition rotation, as
   the seat already does.

This order is fixed because the mirror happens after composition, in the plane.
A rotated and mirrored output therefore needs no extra rule.

## 5. FocalTech downstream nodes

- **Compatibles.** `focaltech,fts_ts` and `focaltech,fts_ts_sec` use the
  existing prefixed FocalTech protocol (`focaltech,*` properties).
- **Frame variant.** The existing parser reads the standard layout (register 0,
  3-byte header, 6 bytes per contact, 12-bit X/Y, explicit up) and rejects any
  frame whose header count, slot IDs or events do not validate. It binds only to
  chips reading 0x54/0x52 or 0x87/0x19. Other variants (EDT M06 and its checksum
  layout) report other IDs and stay unsupported (ENODEV), so a mismatched chip
  fails at probe rather than parsing garbage. A recorded frame sequence from
  each controller of the first machine becomes a parser fixture (section 7).
- **Pinctrl.** Instead of naming states in code, the driver selects the one
  entry of the node's `pinctrl-names` that ends in `_active` (`pmx_ts_active`,
  `pmx_sec_ts_active`, ...). More than one such entry is a probe error; none
  falls back to `default`.
- **Vendor axis properties.** `focaltech,swap-x/y` are vendor values whose
  meaning (mirror, exchange, or a correction for the panel orientation) is not
  documented. They are not interpreted until measured: the person test of
  section 7 records the raw controller corners of each panel and decides the
  mapping, and this document is amended with the result before the series
  lands. Until then the prototype ignores them.

## 6. Bus interface

Following the ipcbus rules (properties are state, methods are actions, channels
are events), on `/kernel/window`:

- **Property `InputBindings`** (read-only): one entry per direct input source:
  `{input: <input id>, phys: <DT path>, panel: <DT path or null>,
  state: "none"|"waiting"|"invalid"|"bound"|"pending"|"client",
  output: <index or null>}`.
- **Methods** `BindInput {input, output}` and `UnbindInput {input}`, with the
  same caller rule as the existing output methods.
- **Channel** `InputBindingsChanged`, carrying only a generation; readers read
  the property.

Touch devices get distinct identities: `phys` is the device's DT path (today
both FocalTech devices say `input/ts`).

## 7. Tests

QEMU selftests on the video selftest fixtures (two fake outputs whose panels are
nodes of a fake FDT, fake touch devices). Running them needs the user's approval
under the standing no-selftest rule for this machine's work; until then they are
written but not run:

- every order of device and output registration ends `bound`, and a device
  whose output does not exist is `waiting` and drops frames;
- an invalid `panel` phandle warns once and drops frames;
- an output removed and added again: `bound` → `waiting` → `bound`;
- an output added while a finger is down: frames keep going to the old output
  through the release, then to the new one; a release queued but not yet
  delivered when the output appears still reaches the old output;
- `BindInput` overrides panel binding, `UnbindInput` restores it;
- the coordinate chain for all four rotations, with and without each mirror,
  against a written table;
- `InputBindings` contents and `InputBindingsChanged` on each transition;
- the FocalTech parser against the recorded frames of both controllers.

On the device (RAM boot): both controllers probe and bind as now, and
`InputBindings` shows them. With a person on the device: touch the four corners
of each screen in each rotation with a raw-coordinate view, record controller
and logical points, settle section 5's vendor axis properties, and confirm every
touch lands under the finger.

## 8. Open questions

- Q1 A DT `panel` phandle on an input node as the general rule: mainline has no
  such binding for touchscreens (it uses `panel` for panel followers). Kept,
  because the downstream DT states it and nothing else does.
- Q2 The vendor axis properties (section 5), decided by measurement.

## Appendix A. Review round 1 (DeepSeek V4 Flash and Tencent HY4, on `5ee39cf9f`)

Both reviews raised the same six findings.

| # | Finding | Change |
|---|---|---|
| 1 | No pending migration; `active_slots` cleared at enqueue, not delivery | `pending` state; the switch happens in the worker after the release is delivered, by a delivered-contacts count (3) |
| 2 | Absent output and bad phandle fall back to the first screen silently | `waiting` and `invalid` states drop frames; a bad phandle warns (3) |
| 3 | Hardware mirror from panel orientation not in the touch mapping | The scanout mirror becomes display state, and a fixed controller → panel → scanout → logical chain (4) |
| 4 | Vendor swap equated with invert; variant boundary by ID only; hard-coded `pmx_sec_ts_active` | Vendor axis properties not interpreted until measured; variants bounded by ID and strict frame validation plus recorded fixtures; pinctrl state chosen from DT data (5) |
| 5 | Binding only in the log; identical device identities | `InputBindings` property, `BindInput`/`UnbindInput` methods, `InputBindingsChanged` channel; `phys` is the DT path (6) |
| 6 | No QEMU selftests for a cross-subsystem state machine | QEMU selftests specified for every transition, the coordinate chain and the parser; running them awaits the user's approval (7) |

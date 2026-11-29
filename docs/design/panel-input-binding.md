# Input devices that lie on a panel

Design date: 2026-11-30. Source baseline: `feat/qcs7790-smp2p` 8b15d1fd2.
Status: design for review by two non-author model families. A prototype runs on
`test/qcs7790-touch` (a6cdc592e) only to measure the hardware.

## 1. Purpose

A machine with two screens has a touchscreen on each. Today every direct input
device (a touchscreen) is routed to the first output unless a client binds it
with `window_input_bind_output()`, so the second screen's touches land on the
first. This design routes a device that lies on a panel to the output that
shows that panel, from facts the DT already states, and brings up the
downstream FocalTech controllers of the first such machine.

## 2. Facts

- Downstream touch nodes name their panel: `panel = <&panel_node>` (the novatek
  driver already follows it for power sequencing through the panel follower).
- The display side knows its panel node: a mainline `display_panel` has a device
  with a DT node; the Qualcomm downstream DSI driver resolves
  `d->downstream_panel`.
- On the first machine: `focaltech,fts_ts` on one I2C bus names the
  1080x1920 panel of DSI 0, `focaltech,fts_ts_sec` on another names the
  1280x960 panel of DSI 1. Both chips report IC ID 0x5452, which the existing
  FocalTech protocol already accepts. The second node calls its pinctrl states
  `pmx_sec_ts_*`. One node has `focaltech,swap-x = <1>`.

## 3. Binding

- `display_connector` gains `of_node panel`: the panel node the sink is, or
  `panel.fdt == NULL`. The DSI driver fills it from the mainline panel's device
  node or from the downstream panel node. `display_output_*` copies it into
  `display_device.panel` next to the physical size and rotation, and
  `display_device_init()` preserves it like the rotation fields.
- `display_get_panel(dev, &node)` returns it, or ENOENT.
- `input_dev` gains `panel_fdt` and `panel_node`. `input_register_device()` fills
  them from the device's DT `panel` phandle when the driver has not set them and
  the device has a DT node.
- The window input layer binds a direct device to the output whose panel node
  equals the device's (same tree, same offset):
  - when the device connects and the output already exists;
  - when an output is added and the device already exists.
  It sets the device's preferred output, and its current output unless a touch
  is in progress; it never overrides an explicit client binding. Each binding
  is logged once, naming the device.
- Devices without a panel, and outputs without one, behave as today.

## 4. FocalTech downstream nodes

- Match `focaltech,fts_ts` and `focaltech,fts_ts_sec` with the existing
  prefixed FocalTech protocol.
- When the prefixed pinctrl state `pmx_ts_active` does not exist, try
  `pmx_sec_ts_active`.
- `<prefix>,swap-x` and `<prefix>,swap-y` mirror an axis, like
  `touchscreen-inverted-x/y`.

## 5. Interaction with rotation

The seat already maps touch coordinates through the output's rotation (touch
reports against the scanout). An output whose panel is mirrored in hardware by
a downstream panel-orientation (the plane flips the scanout) needs the same flip
applied to touch, or touches land mirrored. Whether the first machine needs it
is to be measured with a person on the device; if it does, the output's
hardware flip becomes part of the seat's mapping, in a follow-up.

## 6. Tests

On the device (RAM boot; no QEMU selftests for this work), verified so far:
both controllers probe (1280x960 and 1080x1920, 10 contacts, IRQ level low), the
first binds to `/kernel/window/0` (DSI 0) and the second to `/kernel/window/1`
(DSI 1). Still to verify with a person on the device: each screen's touches
land under the finger, in every rotation.

## 7. Open questions

- Q1 Is a DT `panel` phandle on an input node an acceptable general rule, given
  that mainline has no such binding (mainline drm uses `panel` for panel
  followers only)?
- Q2 Mirroring from the hardware panel orientation (section 5).

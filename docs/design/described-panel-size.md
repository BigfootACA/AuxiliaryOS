# Described panel size

Design date: 2026-12-01. Source baseline: `ac527f30c` (`feat/qcs7790-smp2p`).
Status: revision 1, for review by two non-author model families. Nothing is
implemented.

A machine description (docs/design/machine-description.md) may state the
physical size of a panel's active area when the live device tree does not.
The display core uses it to report millimetres and pixel density, so user
interfaces scale to the real screen instead of a fixed default.

## 1. Problem

The window server reports `widthMm`, `heightMm`, `dpiX` and `dpiY` for an
output only when its display has a physical size
(`kernel/video/window/device-surface.c`, `WINDOW_FEATURE_PHYSICAL_SIZE`). The
shell resolves its UI density from that (`shell_prefs_resolve_dpi()`): a
configured value, else the detected one clamped to 72 to 480, else 130.

A display gets its size from its panel:

- a panel-common panel: `width-mm` and `height-mm` read in
  `display_panel_register()` (`link/panel.c`);
- a Qualcomm downstream DSI panel: `qcom,mdss-pan-physical-width-dimension`
  and `qcom,mdss-pan-physical-height-dimension` read in
  `dsi_downstream_physical_size()` (`qcom-dsi/downstream-binding.c`), called at
  connector registration (`qcom-dsi/registration.c`).

Vendor trees often leave these out, because the vendor's display stack takes
the size from elsewhere. The handheld this work targets is such a machine:
neither of its two default panels states a size, so both outputs report none
and the shell uses 130 dpi on screens of about 320 dpi. Everything is drawn at
about 0.4 times its intended size.

The size is a fact of the hardware that the DT could have stated itself
(panel-common has the properties), so it belongs in a machine description
under section 2.1 of the machine description design.

## 2. Decisions

1. Two `devices/*` properties, `width-mm` and `height-mm`, named and measured
   as in panel-common: millimetres of the active area, the panel's native
   orientation (before any rotation).
2. They are one fact: an entry must state both or neither (section 3.2).
3. The live DT wins: a panel whose live node states a size in its own binding
   never takes the described one (section 3.3).
4. Values are checked by the consumer, like `rotation`: each in 1 to 4000 mm.
5. Read once, when the panel or connector registers: boot-only (section 3.4).
6. Any source the selection admits may carry them: a wrong size changes UI
   scale only, not power, clocks or security (section 3.5).

## 3. Machine description

### 3.1 Format

```dts
devices {
	main-panel {
		match = "match-vendor";
		/* No compatible: named by path. */
		target-path = "/soc/qcom,mdss_mdp@ae00000/qcom,mdss_dsi_vtdr6130_fhd_plus_cmd";
		width-mm = <86>;
		height-mm = <152>;
	};
};
```

Targets follow section 4.1 of the machine description design unchanged:
`target-compatible` when a compatible string names the panel uniquely,
otherwise `target-path`. Downstream DSI panel nodes have no `compatible`, so
they are named by path.

### 3.2 Resolution

The core adds both names to its registered device properties
(`device_properties[]`), so they are served by `machine_description_node_read()`
and take part in the duplicate rule of section 4.2 step 5.

The pair rule is new and runs with the duplicate rule:

- An entry that states exactly one of the two has that property withheld (the
  same per-entry mask the duplicate rule uses), with the reason logged at INFO
  and listed in `Info`.
- Two resolved entries on one node that both state either property have both
  withheld for both entries (the existing per-property duplicate rule, applied
  to each name).

So a size served for a node always comes whole from one entry.

No value check is made in the core; a malformed value (length not 4) is
served as `EINVAL` by `machine_description_node_read_u32()` as today.

### 3.3 Consumer: the display core

A new helper in the display core:

```c
/* The active area of a panel, mm: the live binding first, else a description. */
int display_panel_physical_size(of_node*panel,const char*width_property,
	const char*height_property,uint32_t*width_mm,uint32_t*height_mm);
```

1. If the live node has both `width_property` and `height_property` (the
   caller's binding), use them when each is in 1 to 4000; otherwise
   `EINVAL`, and the description is not consulted.
2. If the live node has either of them, or either of the panel-common names
   (`width-mm`, `height-mm`), the description is shadowed: `ENODATA`. A
   half-stated live size is the DT's statement, not a gap to fill.
3. Else read `width-mm` and `height-mm` through
   `machine_description_node_read_u32()`. Both found and each in 1 to 4000:
   return them and log once at INFO `physical size <w>x<h> mm from the
   machine description`. Either out of range: `EINVAL`, logged at WARN. Not
   found: `ENODATA`.

Callers:

- `display_panel_register()` calls it with `width-mm`/`height-mm` when the
  driver has not set a size, replacing its own reads.
- `dsi_downstream_physical_size()` calls it with
  `qcom,mdss-pan-physical-width-dimension`/`-height-dimension`, replacing its
  own reads. Today it treats a zero value as absent; under the helper a zero
  live value is `EINVAL` and leaves the size unset, the same outcome.

Neither caller fails registration on an error: a panel without a size is
registered as today, with no size.

### 3.4 Lifetime

The size is copied into the connector or panel at registration, so the kind
is boot-only: a runtime replacement of the description (section 6.3) does not
change it until the next registration, and the registry row says so.

### 3.5 Trust

Section 5.3's sources apply unchanged. The size only scales user interfaces;
the shell already clamps the resulting density to 72 to 480. It reaches no
driver decision about power, clocks or memory. No embedded-only restriction is
needed.

## 4. Registry row (machine description section 8)

| Section / property | Owner | Units and semantics | Precedence | Kind (6.3) | After runtime replacement |
|---|---|---|---|---|---|
| `devices/*` `width-mm`, `height-mm` | display core | mm of the panel's active area in its native orientation, panel-common binding; both or neither; each 1 to 4000, checked by the consumer | Live size in the panel's own binding, or any of its size properties > described pair; docs/design/described-panel-size.md §3.3 | boot-only | ignored until the panel registers again |

## 5. The handheld's data

Values from the vendor system's display service on the device
(`dumpsys display`, 2026-12-01): the primary output 1080x1920 at
318.97675 x 320.8421 dpi, the secondary 1280x960 at 318.7451 x 320.8421 dpi.
Each converts back to a whole number of millimetres, so the vendor stack holds
integer sizes: 86 x 152 mm and 102 x 76 mm.

| Output | Default panel (`qcom,dsi-default-panel`) | Size |
|---|---|---|
| primary | `/soc/qcom,mdss_mdp@ae00000/qcom,mdss_dsi_vtdr6130_fhd_plus_cmd` | 86 x 152 mm |
| secondary | `/soc/qcom,mdss_mdp@ae00000/qcom,mdss_dsi_xingxing_4_5_1280_960_cmd` | 102 x 76 mm |

The secondary panel's node name suggests 4.5 inches; the vendor's size gives
5.0. The description uses the vendor's size, which the vendor's UI is tuned
to; a hand measurement can correct it later.

Both entries use the existing `match-vendor` of the handheld's description.
The primary panel node is also the reference board's panel, which is why the
description, not the driver, carries it: it is selected only by this
description's match.

## 6. Tests

### 6.1 QEMU selftests

Machine description (generic code):

- `target-path` to a node without `compatible` resolves and serves both
  values.
- An entry with only `width-mm` serves neither name for it; `Info` lists the
  reason.
- Two entries on one node, each with the pair: neither serves.
- A live `width-mm` on the node shadows the described one (existing rule).

Display core helper:

- live caller binding, both valid: live values; the description not read;
- live caller binding, one zero: `EINVAL`, the description not read;
- live node with only one size property: `ENODATA`;
- no live size, a description pair: the described values, one INFO line;
- no live size, a described value of 0 or 4001: `EINVAL`;
- no live size, no description: `ENODATA`;
- the downstream DSI caller with the fixture tree of
  `qcom-display-dt-selftest.c`: described size reaches the connector.

Reds: each case on the pre-change commit, or a mutation where the pre-change
code cannot express it.

### 6.2 On the device

One RAM boot of the merged tip:

- dmesg: one `physical size 86x152 mm from the machine description` line and
  one `102x76 mm` line;
- the window server's output info for both outputs: `widthMm`/`heightMm` as
  above (swapped for a rotated output), `dpiX`/`dpiY` about 319 and 321;
- the shell's UI density about 320 on both outputs, seen by an on-device
  screenshot of each output.

## 7. Files

- `kernel/firmware/machine/core.c`: two names, the pair rule.
- `kernel/drivers/interaction/display/core/link/panel.c`: the helper, and its
  use in `display_panel_register()`.
- `include/kernel/interaction/display/display-links.h`: the helper's declaration.
- `kernel/drivers/interaction/display/qcom/qcom-dsi/downstream-binding.c`: its
  use.
- `kernel/tests/firmware/machine-description-selftest.c`,
  a display selftest: section 6.1.
- `data/machine/retroid-pocket-duo.dts`: two entries (a separate data commit).
- `docs/design/machine-description.md`: the registry row.

## 8. Open items

- Whether the secondary size of 102 x 76 mm matches the glass: the vendor value
  is used until a measurement says otherwise.

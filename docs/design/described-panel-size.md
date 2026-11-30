# Described panel size

Design date: 2026-12-01. Source baseline: `ac527f30c` (`feat/qcs7790-smp2p`).
Status: revision 3, for review by two non-author model families. Revision 1
(`8d7c1766a`) was reviewed by DeepSeek V4 Flash; revision 2 (`3d00dc533`)
answered its first finding before the report arrived (appendix A), revision 3
the rest (appendix B).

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

The two names are one resolution unit. After the duplicate rule, a resolved
entry that states either name has both withheld (the same per-entry mask the
duplicate rule uses) when:

- it states only one of them;
- either value is not exactly one cell (length 4);
- the duplicate rule withheld either name for it, because another resolved
  entry on the same node states either name.

The reason is logged at INFO and kept in the entry's `Info` reason (the first
reason wins; the entry stays resolved for its other properties). So a size
served for a node always comes whole from one entry, and
`machine_description_node_read()` never serves half of one. The value range is
the consumer's check (section 3.3), as for `rotation`.

### 3.3 Consumer: the display core

Each caller keeps its own reading of its own binding, because the bindings
differ: the downstream reader also accepts sizes written in tenths of a
millimetre (a value above half the pixel count is read as tenths), which a size
in panel-common millimetres must never go through. A new helper in the display
core reads the panel-common size, live or described:

```c
int display_panel_common_size(of_node*panel,const char*const*live_names,
	uint32_t*width_mm,uint32_t*height_mm);
```

Both outputs are zeroed first. Then, in this order:

1. `live_names` is the caller's NULL-terminated list of its own binding's size
   properties (NULL for panel-common panels). If the live node has any of
   them, even half or zero: `ENODATA`. The caller already read them; a size the
   tree states in that binding is never overridden.
2. The live panel-common pair. Both present: read them (step 4 checks). Only
   one present: `ENODATA`; half a live size is the tree's statement, not a gap.
3. Else the described pair through `machine_description_node_read_u32()`.
   Neither found: `ENODATA`.
4. Any read failure (wrong length, either missing) or a value outside 1 to
   4000 mm: `EINVAL` and one WARN naming the source; `EINVAL` wins over
   `ENODATA` whenever anything was found. Otherwise the size, with one INFO
   line `physical size <w>x<h> mm from the machine description` when it is
   described.

Order of precedence, as a whole: a size in the caller's own binding, then a
whole live panel-common pair, then a described pair. No result mixes sources.

Callers, each only when its own reading found no usable size:

- `display_panel_register()`, with `NULL`, when the driver has not set a size.
  It replaces the function's own panel-common read, adding the range check.
- `dsi_downstream_physical_size()`, with
  `qcom,mdss-pan-physical-width-dimension` and `-height-dimension`. Its
  tenths rule stays on those live values only.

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
| `devices/*` `width-mm`, `height-mm` | display core | mm of the panel's active area in its native orientation, panel-common binding; one unit: both or neither, one cell each, a duplicate on either withholds both; each 1 to 4000, checked by the consumer | Live size in the reader's own binding > whole live panel-common pair > described pair; half a live size shadows; docs/design/described-panel-size.md §3.3 | boot-only | ignored until the panel registers again |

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
- Two entries on one node, one with the pair and one with only `width-mm`
  (and again with only `height-mm`): neither name serves.
- A `width-mm` two cells long: neither name serves; `Info` says why.
- A live `width-mm` on the node shadows the described one (existing rule).

Through the two existing readers, so every case runs on the pre-change code
too (`panel-size` selftest):

- downstream: no live size and a described pair: the described size;
- downstream: a live size wins; a live size in tenths is still read as tenths;
- downstream: a live zero, a half-stated live size, or half a panel-common
  size on the node: no size, the description not used;
- downstream: a whole live panel-common pair and a described pair: the live
  panel-common size;
- downstream: a described 0 or 4001 is refused; 4000 is accepted;
- downstream: a described 600 x 1000 on a 1080 x 1920 mode stays 600 x 1000
  (the tenths rule is the live binding's only);
- panel-common: a described pair fills an unset size; a driver-set size and a
  live `width-mm`/`height-mm` win; a half-stated live size shadows;
- either: no description and no live size: no size.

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

## Appendix A. Revision 2

Writing the tests of section 6.1 against the pre-change code showed that
`dsi_downstream_physical_size()` reads a live value above half the pixel
count as tenths of a millimetre. Revision 1's helper read the live binding for
both callers, so it would either drop that rule or apply it to described
sizes, which are millimetres. Revision 2 leaves each caller's live reading as
it is and gives the helper only the fallback (section 3.3), with tests that the
tenths rule still applies to live values and never to described ones.

## Appendix B. Review of revision 1 (DeepSeek V4 Flash)

| # | Finding | Answer |
|---|---|---|
| 1 | The downstream tenths rule is lost | Revision 2 (appendix A): each reader keeps its own binding; tests for live tenths and described millimetres (6.1) |
| 2 | A whole live panel-common pair is dropped on the DSI path | The helper reads the live panel-common pair before the description; half of one still shadows (3.3 step 2); DSI test with only a live panel-common pair |
| 3 | The pair is not atomic through the duplicate rule | The two names are one unit: half, a malformed value, or a duplicate on either withholds both (3.2); tests for a whole size beside a lone width and beside a lone height |
| 4 | A malformed described value is silent | The core withholds a size that is not one cell each and records why in `Info` (3.2); the helper zeroes its outputs and returns `EINVAL` with one WARN for any read or range failure (3.3 step 4); a wrong-length test |

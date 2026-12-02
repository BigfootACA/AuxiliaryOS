# Panel descriptions

`data/panel/*.dts` are built-in panel descriptions for panel data that neither
the mainline nor the vendor device tree carries. Each file describes the panels
of one design, with root compatible `auxiliaryos,panel-description`, and is
embedded in the kernel. A description is selected by the panel's own identity,
never by the machine, so the same panel gets the same data on every board.
C code contains no panel identification and no panel values.

## Selection

A panel node is the downstream DSI panel node or the mainline panel node.

1. `match-downstream`: each property names a panel node property and lists the
   accepted values. A string property lists strings; any other property lists
   values of the panel property's own length. The panel matches when one of
   its properties equals one listed value, for example
   `qcom,mdss-dsi-panel-name` or `mi,panel-id`.
2. `match-mainline`: `compatible` lists strings; the panel matches when its
   node is compatible with one of them.

All descriptions are tried with the downstream rules first, then all with the
mainline rule; the first match wins. No match selects no description.

## Display stream compression

Optional single u32 cells on the root override the DSC encoder's rate control
table for the panel's DSC modes. Both the generated Windows panel XML and the
DSI host's DSC PPS use the same selected values.

| Property | Meaning | Panel XML tag |
| --- | --- | --- |
| `auxiliaryos,dsc-first-line-bpg-offset` | Extra bits per group on the first line of a slice | `DSIDSCFirstLineBpgOffset` |
| `auxiliaryos,dsc-range-max-qp0` | Maximum quantization parameter of RC buffer range 0 | `DSIDSCRangeMaxQp0` |

Values 1 through 31 apply. An absent property, zero or a malformed value keeps
the encoder's table, and the XML tag is not written.

The Xiaomi P81 values come from the panel itself: its NT36532 DDIC presets the
decoder with init command 0x91, whose nfl_bpg_offset 0x0486 corresponds to
first_line_bpg_offset 13 for 24-line slices, and range_max_qp[0] 8 is the
Qualcomm rate control table for this panel.

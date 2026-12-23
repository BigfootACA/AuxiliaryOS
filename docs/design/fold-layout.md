# Foldable output policy

For a display with a horizontal hinge, start the desktop session with
`--hinge-display DISPLAY:SENSOR[:GAP]`. The indices identify the display
and the `hinge-fold` sensor instance in this session. GAP is the height of
the centered hinge in output pixels; it defaults to zero for a continuous
panel. Other displays keep their own layout. A standalone window manager
accepts the corresponding `--display`, `--hinge` and `--hinge-gap`.

The manager subscribes to the sensor's Changed channel and reads HingeState
at attachment and after notifications. The sensor owns angle filtering; the
manager starts a 100 ms stability timer after an adjacent tabletop/flat
sample. It changes the selected posture when that timer expires without a
newer hinge event, and restarts the timer for each newer sample. It keeps the
selected posture across a book sample. This prevents a boundary sample from
tearing down and rebuilding the split.
In automatic mode, folded selects Phone; flat and tabletop select Tablet.
Intermediate book posture keeps the last stable mode; an unknown posture
clears it and uses the existing display policy. Explicit desktop modes
still win. A fold does not start or replace any application.

A manager publishes a read-only FoldLayout property on its existing
per-output bus object when a hinge is bound, or when the output is the
device's own touch panel with a known size or form factor; docking a keyboard
then changes desktopType. It also publishes it for a television and for an
output that runs the TV layout, so that applications scale to the layout in
use. A published property stays current. It contains desktopType, posture and
regions.
Regions are in output pixels (`x`, `y`, `width`, `height`); in tabletop
Tablet mode they are ordered top, bottom, exclude the physical gap and
are clipped to the workarea. A 90 or 270 degree output rotation turns a
tabletop hinge into the book posture and suppresses the top/bottom split. If
both regions cannot fit, the list is empty.
An application may watch this property and use both regions for one window.
An existing split places its two clients in these regions; the hinge cannot
be dragged. If the active desktop has a focused visible client with split
capability and exactly one other visible, unsnapped split-capable client with
the same nonempty application identity, entering tabletop pairs those two.
Unrelated clients and a single client are left alone. Unfolding restores that
pair's original placements, or the ordinary split ratio for a pair that the
user had already split.

This policy describes one horizontal hinge. It does not infer a hinge
assignment from enumeration order or use a fixture's panel dimensions.

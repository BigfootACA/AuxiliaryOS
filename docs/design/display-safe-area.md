# Display panel safe area

Panel nodes may describe pixels their active area cannot show. The properties
use the panel's native orientation and pixel coordinates, independent of the
display controller or SoC:

```dts
panel {
	/* x, y, width, height for each non-display rectangle. */
	cutouts = <120 0 56 28>, <300 16 40 40>;

	/* One radius for every corner, or top-left, top-right,
	 * bottom-right, bottom-left in pixels. */
	rounded-corners = <18 18 10 10>;
};
```

`cutouts` must contain one or more complete four-cell rectangles and at most
four rectangles. `rounded-corners` accepts one or four cells. A panel without
either property has no safe area. Malformed optional geometry is ignored with
a warning naming the panel node and property, and also falls back to no safe
area; it never prevents the display from probing.

The display core keeps this native geometry in the output capabilities. The
GUI library rotates each rectangle into the current logical surface and
projects it to the nearest edge to produce left, top, right and bottom
insets. Rounded corners contribute their radii to both adjacent edges.

The shell publishes those insets to the window manager. Ordinary windows keep
inside both the shell chrome and the safe area; fullscreen windows keep inside
the safe area alone. An application may ask for its own window to extend into
the cutout while still respecting the shell chrome.

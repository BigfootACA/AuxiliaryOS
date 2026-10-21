/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * One visual language for every canvas application: the metrics below are
 * derived from the display density and the window width, so the same code
 * lays out a pointer-driven window and a phone-sized one, and the drawing
 * helpers keep chrome identical across applications.
 */

#ifndef AUXILIARYOS_GUI_STYLE_H
#define AUXILIARYOS_GUI_STYLE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/canvas.h>
#include<gui/font.h>
#include<gui/scroll.h>
#include<gui/theme.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_style gui_style;
typedef enum gui_style_state gui_style_state;
typedef enum gui_style_surface gui_style_surface;

/* Width below which a window is laid out for a touch screen. */
#define GUI_STYLE_COMPACT_WIDTH 560U

enum gui_style_state{
	GUI_STYLE_NORMAL,
	GUI_STYLE_ACTIVE,   /* selected, checked, or the current mode */
	GUI_STYLE_PRESSED,
	GUI_STYLE_DISABLED,
};

enum gui_style_surface{
	GUI_STYLE_SURFACE_WINDOW,  /* the page behind everything */
	GUI_STYLE_SURFACE_RAISED,  /* bars, headers, cards */
	GUI_STYLE_SURFACE_SUNKEN,  /* content wells and lists */
};

struct gui_style{
	gui_theme theme;
	const gui_font*ui;    /* proportional face for chrome */
	const gui_font*mono;  /* fixed-width face for content */
	uint32_t dpi;
	bool compact;
	/* Metrics, all already scaled for the display density. */
	uint16_t unit;        /* base spacing step */
	uint16_t gap;         /* between sibling controls */
	uint16_t pad;         /* inside a container */
	uint16_t radius;
	uint16_t control;     /* button height */
	uint16_t bar;         /* toolbar or app bar height */
	uint16_t row;         /* list row height */
	uint16_t status;      /* status strip height */
	uint16_t header;      /* column header height */
};

/* Resolve the palette from the saved preferences and size it for a window. */
/*
 * Defined alongside the drawing helpers: an application that only needs the
 * metrics (an LVGL one, say) links neither, and its style carries no fonts.
 */
extern void gui_style_attach_fonts(gui_style*style);
extern void gui_style_init(gui_style*style,uint32_t width);
/* Density of the output this process draws on; an automatic prefs dpi resolves to it. */
extern void gui_style_set_output_dpi(uint32_t dpi);
/* Same, for callers that already own a palette. */
extern void gui_style_init_theme(
	gui_style*style,const gui_theme*theme,uint32_t dpi,uint32_t width
);
extern bool gui_style_sync(gui_style*style,uint32_t width);

/*
 * Applications own one window, so the resolved style is kept here rather than
 * threaded through every layout and render signature. Call the update when the
 * window is created or reconfigured; it reports whether anything moved.
 */
extern const gui_style*gui_style_current(void);
extern bool gui_style_update(uint32_t width);
/* A length given at SHELL_PREFS_DPI_DEFAULT, scaled to the shared style's density. */
extern uint32_t gui_style_px(uint32_t base_px);

extern gui_color gui_style_surface_color(
	const gui_style*style,gui_style_surface surface
);
/* Vertically centred baseline for one line of chrome text inside a box. */
extern int32_t gui_style_baseline(const gui_style*style,const gui_rect*box);
extern int gui_style_text(
	gui_canvas*canvas,const gui_font*font,const gui_rect*clip,
	gui_point origin,const char*text,gui_color color
);
extern int gui_style_text_centered(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	const char*text,gui_color color
);
extern int gui_style_fill_surface(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	gui_style_surface surface
);
extern int gui_style_separator(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,bool bottom
);
extern int gui_style_button(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	const char*label,gui_style_state state
);
/* A title strip; subtitle may be NULL. Returns the remaining content area. */
extern int gui_style_app_bar(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	const char*title,const char*subtitle
);
/*
 * Every scrollable view draws this, so a clipped list always says so and the
 * reader can see where they are. Nothing is drawn when it all fits.
 */
extern int gui_style_scrollbar(
	gui_canvas*canvas,const gui_style*style,const gui_rect*viewport,
	const gui_scroll_view*view,gui_scroll_axis axis
);
extern gui_rect gui_style_scrollbar_track(
	const gui_style*style,const gui_rect*viewport,gui_scroll_axis axis
);
extern uint16_t gui_style_scrollbar_width(const gui_style*style);
/*
 * Draw an ARGB8888 image with straight alpha, centred in the box. Used for the
 * icons that come out of the window manager's shared pool.
 */
extern int gui_style_image(
	gui_canvas*canvas,const gui_rect*box,const uint32_t*pixels,
	uint32_t width,uint32_t height,size_t stride
);
extern int gui_style_row(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	gui_style_state state,bool alternate
);
/* Measured width of one line of chrome text. */
extern uint32_t gui_style_text_width(const gui_style*style,const char*text);
/* Width a button needs for its label. */
extern uint32_t gui_style_button_width(const gui_style*style,const char*label);

#ifdef __cplusplus
}
#endif

#endif

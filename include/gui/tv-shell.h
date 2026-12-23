/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_TV_SHELL_H
#define AUXILIARYOS_GUI_TV_SHELL_H

#include<gui/geometry.h>
#include<gui/shell-prefs.h>
#include<stdint.h>

/* Kept clear inside the calibrated overscan on each edge. */
#define GUI_TV_CONTENT_INSET_DP 32U
/* Viewed from across a room: an automatic density is raised by this much. */
#define GUI_TV_UI_SCALE_PERCENT 150U

/*
 * An automatic mode on an external output whose display declares itself a
 * television is TV; size and ordinary monitors never are. A handheld keeps its
 * own controller shell. features and form_factor are the output's caps.
 */
extern shell_prefs_mode gui_tv_resolve_mode(
	shell_prefs_mode mode,uint32_t features,uint32_t form_factor
);
/* As shell_prefs_resolve_dpi(), with the TV scale on an automatic density. */
extern uint32_t gui_tv_resolve_dpi(
	shell_prefs_mode mode,uint32_t features,uint32_t form_factor,
	uint32_t configured,uint32_t detected
);
/*
 * What a TV shows of output: inside the preferences' overscan and the content
 * inset. ENOSPC when that would leave less than a quarter of either dimension.
 */
extern int gui_tv_workspace_rect(
	const gui_rect*output,const shell_prefs*prefs,uint32_t dpi,gui_rect*rect
);

#endif

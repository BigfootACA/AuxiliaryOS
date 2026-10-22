/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_SCROLL_H
#define AUXILIARYOS_GUI_SCROLL_H

#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_SCROLL_WHEEL_HI_RES_UNITS 120

typedef struct gui_scroll_axis_input gui_scroll_axis_input;

/* What a high-resolution wheel turned short of a whole step, kept for the next turn. */
struct gui_scroll_axis_input{
	int64_t vertical_remainder;
	int64_t horizontal_remainder;
};

extern void gui_scroll_axis_input_reset(gui_scroll_axis_input*input);
extern int gui_scroll_axis_input_steps(
	gui_scroll_axis_input*input,uint16_t code,int32_t value
);

#ifdef __cplusplus
}
#endif

#endif

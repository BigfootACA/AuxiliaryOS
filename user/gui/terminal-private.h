/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_GUI_TERMINAL_PRIVATE_H
#define AUXILIARYOS_USER_GUI_TERMINAL_PRIVATE_H

#include<gui/terminal.h>

enum{
	GUI_TERMINAL_PARSE_TEXT,
	GUI_TERMINAL_PARSE_ESCAPE,
	GUI_TERMINAL_PARSE_CSI,
	GUI_TERMINAL_PARSE_OSC,
	GUI_TERMINAL_PARSE_OSC_ESCAPE,
	GUI_TERMINAL_PARSE_CHARSET_G0,
	GUI_TERMINAL_PARSE_CHARSET_G1,
};

extern bool gui_terminal_valid(const gui_terminal*terminal);
extern void gui_terminal_damage(gui_terminal*terminal,size_t first,size_t last);
extern void gui_terminal_clear_columns(
	gui_terminal*terminal,size_t row,size_t first,size_t last
);
extern void gui_terminal_clear_rows(gui_terminal*terminal,size_t first,size_t last);
extern bool gui_terminal_switch_buffer(gui_terminal*terminal,bool alternate);
extern void gui_terminal_clear_screen(gui_terminal*terminal,bool home);
extern void gui_terminal_soft_reset(gui_terminal*terminal);
extern void gui_terminal_scroll_up(gui_terminal*terminal,size_t rows);
extern void gui_terminal_scroll_down(gui_terminal*terminal,size_t rows);
extern void gui_terminal_linefeed(gui_terminal*terminal);
extern void gui_terminal_reverse_index(gui_terminal*terminal);
extern void gui_terminal_insert_characters(gui_terminal*terminal,size_t count);
extern void gui_terminal_delete_characters(gui_terminal*terminal,size_t count);
extern void gui_terminal_erase_characters(gui_terminal*terminal,size_t count);
extern void gui_terminal_insert_lines(gui_terminal*terminal,size_t count);
extern void gui_terminal_delete_lines(gui_terminal*terminal,size_t count);
extern void gui_terminal_set_tab_stop(gui_terminal*terminal,size_t column,bool enabled);
extern void gui_terminal_clear_tab_stops(gui_terminal*terminal);
extern void gui_terminal_tab_forward(gui_terminal*terminal,size_t count);
extern void gui_terminal_tab_backward(gui_terminal*terminal,size_t count);
extern void gui_terminal_put(gui_terminal*terminal,uint32_t code);
extern void gui_terminal_set_palette_color(gui_terminal*terminal,size_t index,gui_color color);
extern void gui_terminal_reset_palette_color(gui_terminal*terminal,size_t index);
extern void gui_terminal_reset_palette(gui_terminal*terminal);

#endif

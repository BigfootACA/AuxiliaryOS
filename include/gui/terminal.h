/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_TERMINAL_H
#define AUXILIARYOS_GUI_TERMINAL_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<gui/font.h>
#include<gui/theme.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_TERMINAL_CSI_PARAMETERS 16
#define GUI_TERMINAL_TITLE_MAX 64
#define GUI_TERMINAL_OSC_MAX 256
#define GUI_TERMINAL_PALETTE_COLORS 256U
#define GUI_TERMINAL_MAX_COMBINING 4U
#define GUI_TERMINAL_MAX_COLUMNS 4096U
#define GUI_TERMINAL_TAB_STOP_WORDS ((GUI_TERMINAL_MAX_COLUMNS+63U)/64U)

typedef enum gui_terminal_attribute gui_terminal_attribute;
typedef enum gui_terminal_mouse_mode gui_terminal_mouse_mode;
typedef struct gui_terminal_cell gui_terminal_cell;
typedef struct gui_terminal_buffer_state gui_terminal_buffer_state;
typedef struct gui_terminal gui_terminal;
typedef int(*gui_terminal_response_fn)(void*opaque,const void*data,size_t length);
typedef void(*gui_terminal_scrollback_fn)(
	void*opaque,const gui_terminal*terminal,const gui_terminal_cell*row
);

enum gui_terminal_attribute{
	GUI_TERMINAL_BOLD=1U<<0,
	GUI_TERMINAL_UNDERLINE=1U<<1,
	GUI_TERMINAL_INVERSE=1U<<2,
	GUI_TERMINAL_DIM=1U<<3,
	GUI_TERMINAL_ITALIC=1U<<4,
	GUI_TERMINAL_BLINK=1U<<5,
	GUI_TERMINAL_HIDDEN=1U<<6,
	GUI_TERMINAL_STRIKETHROUGH=1U<<7,
};

enum gui_terminal_mouse_mode{
	GUI_TERMINAL_MOUSE_DISABLED,
	GUI_TERMINAL_MOUSE_X10,
	GUI_TERMINAL_MOUSE_BUTTON,
	GUI_TERMINAL_MOUSE_DRAG,
	GUI_TERMINAL_MOUSE_ANY,
};

struct gui_terminal_cell{
	uint32_t code;
	uint32_t combining[GUI_TERMINAL_MAX_COMBINING];
	gui_color foreground;
	gui_color background;
	uint16_t attributes;
	uint8_t foreground_index;
	uint8_t background_index;
	uint8_t combining_count;
	bool foreground_indexed;
	bool background_indexed;
	bool continuation;
};

struct gui_terminal_buffer_state{
	size_t row_origin;
	size_t scroll_top;
	size_t scroll_bottom;
	size_t cursor_column;
	size_t cursor_row;
	size_t saved_column;
	size_t saved_row;
	gui_color saved_foreground;
	gui_color saved_background;
	uint16_t saved_attributes;
	uint8_t saved_foreground_index;
	uint8_t saved_background_index;
	bool saved_foreground_indexed;
	bool saved_background_indexed;
	bool saved_origin_mode;
	bool saved_autowrap;
	bool wrap_pending;
	bool saved_wrap_pending;
	bool saved_g0_graphics;
	bool saved_g1_graphics;
	bool saved_use_g1;
};

struct gui_terminal{
	gui_terminal_cell*cells;
	size_t cell_count;
	gui_terminal_cell*primary_cells;
	size_t primary_cell_count;
	gui_terminal_cell*alternate_cells;
	size_t alternate_cell_count;
	gui_terminal_response_fn response;
	void*response_opaque;
	gui_terminal_scrollback_fn scrollback;
	void*scrollback_opaque;
	gui_terminal_buffer_state primary_state;
	gui_terminal_buffer_state alternate_state;
	size_t columns;
	size_t rows;
	size_t row_origin;
	size_t scroll_top;
	size_t scroll_bottom;
	size_t cursor_column;
	size_t cursor_row;
	size_t saved_column;
	size_t saved_row;
	gui_color default_foreground;
	gui_color default_background;
	gui_color foreground;
	gui_color background;
	gui_color saved_foreground;
	gui_color saved_background;
	gui_color palette[GUI_TERMINAL_PALETTE_COLORS];
	uint16_t attributes;
	uint16_t saved_attributes;
	uint8_t foreground_index;
	uint8_t background_index;
	uint8_t saved_foreground_index;
	uint8_t saved_background_index;
	gui_terminal_mouse_mode mouse_mode;
	uint8_t parser_state;
	uint8_t utf8_length;
	uint8_t utf8_expected;
	uint8_t utf8[4];
	uint8_t csi_count;
	uint8_t csi_intermediate;
	uint32_t csi_parameters[GUI_TERMINAL_CSI_PARAMETERS];
	uint64_t tab_stops[GUI_TERMINAL_TAB_STOP_WORDS];
	uint32_t last_graphic_code;
	uint32_t osc_command;
	size_t osc_length;
	char osc_buffer[GUI_TERMINAL_OSC_MAX];
	char title[GUI_TERMINAL_TITLE_MAX];
	bool csi_private;
	bool csi_invalid;
	bool osc_has_command;
	bool osc_command_complete;
	bool osc_overflow;
	bool title_changed;
	bool cursor_visible;
	bool application_cursor_keys;
	bool application_keypad;
	bool reverse_video;
	bool foreground_indexed;
	bool background_indexed;
	bool saved_foreground_indexed;
	bool saved_background_indexed;
	bool origin_mode;
	bool autowrap;
	bool insert_mode;
	bool wrap_pending;
	bool saved_origin_mode;
	bool saved_autowrap;
	bool saved_wrap_pending;
	bool g0_graphics;
	bool g1_graphics;
	bool use_g1;
	bool saved_g0_graphics;
	bool saved_g1_graphics;
	bool saved_use_g1;
	bool focus_reporting;
	bool bracketed_paste;
	bool alternate_active;
	bool mouse_sgr;
	bool damage_valid;
	size_t damage_first;
	size_t damage_last;
	uint64_t scroll_sequence;
};

extern int gui_terminal_init(
	gui_terminal*terminal,gui_terminal_cell*cells,size_t cell_count,
	size_t columns,size_t rows
);
extern int gui_terminal_reset(gui_terminal*terminal);
extern int gui_terminal_set_alternate_buffer(
	gui_terminal*terminal,gui_terminal_cell*cells,size_t cell_count
);
extern int gui_terminal_set_scrollback_handler(
	gui_terminal*terminal,gui_terminal_scrollback_fn handler,void*opaque
);
extern int gui_terminal_set_response_handler(
	gui_terminal*terminal,gui_terminal_response_fn handler,void*opaque
);
extern int gui_terminal_feed(gui_terminal*terminal,const void*data,size_t length);
extern const gui_terminal_cell*gui_terminal_cell_at(
	const gui_terminal*terminal,size_t column,size_t row
);
extern int gui_terminal_set_cursor(gui_terminal*terminal,size_t column,size_t row);
extern void gui_terminal_set_cursor_visible(gui_terminal*terminal,bool visible);
extern bool gui_terminal_take_title(gui_terminal*terminal,const char**title);
extern bool gui_terminal_take_damage(gui_terminal*terminal,size_t*first,size_t*count);
extern int gui_terminal_draw(
	gui_canvas*canvas,const gui_terminal*terminal,
	const gui_rect*frame,const gui_font*font
);

#ifdef __cplusplus
}
#endif

#endif

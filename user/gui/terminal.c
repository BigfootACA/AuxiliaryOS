/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<limits.h>

bool gui_terminal_valid(const gui_terminal*terminal){
	if(!terminal||!terminal->cells||!terminal->primary_cells||
		!terminal->columns||!terminal->rows)return false;
	if(terminal->columns>SIZE_MAX/terminal->rows)return false;
	return terminal->cell_count>=terminal->columns*terminal->rows&&
		terminal->primary_cell_count>=terminal->columns*terminal->rows&&
		terminal->row_origin<terminal->rows&&terminal->cursor_column<terminal->columns&&
		terminal->cursor_row<terminal->rows;
}

static size_t gui_terminal_physical_row(const gui_terminal*terminal,size_t row){
	size_t remaining=terminal->rows-terminal->row_origin;
	return row<remaining?terminal->row_origin+row:row-remaining;
}

static gui_terminal_cell*gui_terminal_cell_mutable(
	gui_terminal*terminal,size_t column,size_t row
){
	return &terminal->cells[gui_terminal_physical_row(terminal,row)*terminal->columns+column];
}

const gui_terminal_cell*gui_terminal_cell_at(
	const gui_terminal*terminal,size_t column,size_t row
){
	if(!gui_terminal_valid(terminal)||column>=terminal->columns||row>=terminal->rows){
		errno=EINVAL;
		return NULL;
	}
	return &terminal->cells[gui_terminal_physical_row(terminal,row)*terminal->columns+column];
}

void gui_terminal_damage(gui_terminal*terminal,size_t first,size_t last){
	if(first>=last||first>=terminal->rows)return;
	if(last>terminal->rows)last=terminal->rows;
	if(!terminal->damage_valid)
		terminal->damage_first=first,terminal->damage_last=last,terminal->damage_valid=true;
	else{
		if(first<terminal->damage_first)terminal->damage_first=first;
		if(last>terminal->damage_last)terminal->damage_last=last;
	}
}

static void gui_terminal_store_buffer_state(
	const gui_terminal*terminal,gui_terminal_buffer_state*state
){
	state->row_origin=terminal->row_origin;
	state->cursor_column=terminal->cursor_column;
	state->cursor_row=terminal->cursor_row;
	state->saved_column=terminal->saved_column;
	state->saved_row=terminal->saved_row;
	state->saved_foreground=terminal->saved_foreground;
	state->saved_background=terminal->saved_background;
	state->saved_attributes=terminal->saved_attributes;
	state->saved_origin_mode=terminal->saved_origin_mode;
	state->saved_autowrap=terminal->saved_autowrap;
}

static void gui_terminal_load_buffer_state(
	gui_terminal*terminal,const gui_terminal_buffer_state*state
){
	terminal->row_origin=state->row_origin;
	terminal->cursor_column=state->cursor_column;
	terminal->cursor_row=state->cursor_row;
	terminal->saved_column=state->saved_column;
	terminal->saved_row=state->saved_row;
	terminal->saved_foreground=state->saved_foreground;
	terminal->saved_background=state->saved_background;
	terminal->saved_attributes=state->saved_attributes;
	terminal->saved_origin_mode=state->saved_origin_mode;
	terminal->saved_autowrap=state->saved_autowrap;
}

static void gui_terminal_reset_buffer_state(
	gui_terminal*terminal,gui_terminal_buffer_state*state
){
	*state=(gui_terminal_buffer_state){
		.saved_foreground=terminal->default_foreground,
		.saved_background=terminal->default_background,
		.saved_autowrap=true,
	};
}

static void gui_terminal_blank_cell(gui_terminal*terminal,size_t column,size_t row){
	*gui_terminal_cell_mutable(terminal,column,row)=(gui_terminal_cell){
		.code=' ',
		.foreground=terminal->foreground,
		.background=terminal->background,
	};
}

void gui_terminal_clear_columns(
	gui_terminal*terminal,size_t row,size_t first,size_t last
){
	if(first>terminal->columns)first=terminal->columns;
	if(last>terminal->columns)last=terminal->columns;
	for(size_t column=first;column<last;column++)gui_terminal_blank_cell(terminal,column,row);
	gui_terminal_damage(terminal,row,row+1);
}

void gui_terminal_clear_rows(gui_terminal*terminal,size_t first,size_t last){
	if(last>terminal->rows)last=terminal->rows;
	for(size_t row=first;row<last;row++)gui_terminal_clear_columns(terminal,row,0,terminal->columns);
}

bool gui_terminal_switch_buffer(gui_terminal*terminal,bool alternate){
	gui_terminal_buffer_state*current,*next;
	if(terminal->alternate_active==alternate)return true;
	if(alternate&&!terminal->alternate_cells)return false;
	current=terminal->alternate_active?
		&terminal->alternate_state:&terminal->primary_state;
	next=alternate?&terminal->alternate_state:&terminal->primary_state;
	gui_terminal_store_buffer_state(terminal,current);
	if(alternate){
		terminal->cells=terminal->alternate_cells;
		terminal->cell_count=terminal->alternate_cell_count;
	}else{
		terminal->cells=terminal->primary_cells;
		terminal->cell_count=terminal->primary_cell_count;
	}
	terminal->alternate_active=alternate;
	gui_terminal_load_buffer_state(terminal,next);
	gui_terminal_damage(terminal,0,terminal->rows);
	return true;
}

void gui_terminal_clear_screen(gui_terminal*terminal,bool home){
	terminal->row_origin=0;
	gui_terminal_clear_rows(terminal,0,terminal->rows);
	if(home)terminal->cursor_column=0,terminal->cursor_row=0;
	gui_terminal_damage(terminal,0,terminal->rows);
}

void gui_terminal_scroll_up(gui_terminal*terminal){
	terminal->row_origin=(terminal->row_origin+1)%terminal->rows;
	gui_terminal_clear_columns(terminal,terminal->rows-1,0,terminal->columns);
	gui_terminal_damage(terminal,0,terminal->rows);
}

void gui_terminal_scroll_down(gui_terminal*terminal){
	terminal->row_origin=terminal->row_origin?terminal->row_origin-1:terminal->rows-1;
	gui_terminal_clear_columns(terminal,0,0,terminal->columns);
	gui_terminal_damage(terminal,0,terminal->rows);
}

void gui_terminal_linefeed(gui_terminal*terminal){
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	if(terminal->cursor_row+1<terminal->rows)terminal->cursor_row++;
	else gui_terminal_scroll_up(terminal);
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
}

void gui_terminal_put(gui_terminal*terminal,uint32_t code){
	gui_terminal_cell*cell=gui_terminal_cell_mutable(
		terminal,terminal->cursor_column,terminal->cursor_row
	);
	*cell=(gui_terminal_cell){
		.code=code,
		.foreground=terminal->foreground,
		.background=terminal->background,
		.attributes=terminal->attributes,
	};
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	terminal->cursor_column++;
	if(terminal->cursor_column==terminal->columns&&terminal->autowrap){
		terminal->cursor_column=0;
		gui_terminal_linefeed(terminal);
	}else if(terminal->cursor_column==terminal->columns)terminal->cursor_column--;
}

int gui_terminal_set_cursor(gui_terminal*terminal,size_t column,size_t row){
	if(!gui_terminal_valid(terminal)||column>=terminal->columns||row>=terminal->rows){
		errno=EINVAL;
		return -1;
	}
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	terminal->cursor_column=column,terminal->cursor_row=row;
	gui_terminal_damage(terminal,row,row+1);
	return 0;
}

void gui_terminal_set_cursor_visible(gui_terminal*terminal,bool visible){
	if(!gui_terminal_valid(terminal)||terminal->cursor_visible==visible)return;
	terminal->cursor_visible=visible;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
}

static void gui_terminal_fill_buffer(gui_terminal*terminal,gui_terminal_cell*cells){
	gui_terminal_cell blank={
		.code=' ',
		.foreground=terminal->default_foreground,
		.background=terminal->default_background,
	};
	for(size_t index=0;index<terminal->columns*terminal->rows;index++)cells[index]=blank;
}

int gui_terminal_init(
	gui_terminal*terminal,gui_terminal_cell*cells,size_t cell_count,
	size_t columns,size_t rows
){
	if(!terminal||!cells||!columns||!rows||columns>SIZE_MAX/rows||
		cell_count<columns*rows){errno=EINVAL;return -1;}
	*terminal=(gui_terminal){
		.cells=cells,
		.cell_count=cell_count,
		.primary_cells=cells,
		.primary_cell_count=cell_count,
		.columns=columns,
		.rows=rows,
		.default_foreground=GUI_COLOR(229,229,229,255),
		.default_background=GUI_COLOR_BLACK,
		.cursor_visible=true,
		.autowrap=true,
	};
	return gui_terminal_reset(terminal);
}

int gui_terminal_reset(gui_terminal*terminal){
	if(!gui_terminal_valid(terminal)){errno=EINVAL;return -1;}
	terminal->cells=terminal->primary_cells;
	terminal->cell_count=terminal->primary_cell_count;
	terminal->alternate_active=false;
	terminal->foreground=terminal->default_foreground;
	terminal->background=terminal->default_background;
	terminal->attributes=0,terminal->parser_state=GUI_TERMINAL_PARSE_TEXT;
	terminal->utf8_length=terminal->utf8_expected=0;
	terminal->csi_count=0,terminal->csi_private=false;
	terminal->osc_command=0,terminal->osc_length=0;
	terminal->osc_has_command=false,terminal->osc_command_complete=false;
	terminal->osc_overflow=false,terminal->title_changed=false;
	terminal->cursor_visible=true,terminal->application_cursor_keys=false;
	terminal->origin_mode=false,terminal->autowrap=true;
	terminal->focus_reporting=false,terminal->bracketed_paste=false;
	terminal->mouse_mode=GUI_TERMINAL_MOUSE_DISABLED,terminal->mouse_sgr=false;
	gui_terminal_reset_buffer_state(terminal,&terminal->primary_state);
	gui_terminal_reset_buffer_state(terminal,&terminal->alternate_state);
	gui_terminal_load_buffer_state(terminal,&terminal->primary_state);
	gui_terminal_fill_buffer(terminal,terminal->primary_cells);
	if(terminal->alternate_cells)gui_terminal_fill_buffer(terminal,terminal->alternate_cells);
	gui_terminal_damage(terminal,0,terminal->rows);
	return 0;
}

int gui_terminal_set_alternate_buffer(
	gui_terminal*terminal,gui_terminal_cell*cells,size_t cell_count
){
	if(!gui_terminal_valid(terminal)||!cells||cells==terminal->primary_cells||
		cell_count<terminal->columns*terminal->rows){errno=EINVAL;return -1;}
	if(terminal->alternate_active){errno=EBUSY;return -1;}
	terminal->alternate_cells=cells,terminal->alternate_cell_count=cell_count;
	gui_terminal_reset_buffer_state(terminal,&terminal->alternate_state);
	gui_terminal_fill_buffer(terminal,cells);
	return 0;
}

bool gui_terminal_take_title(gui_terminal*terminal,const char**title){
	if(!terminal||!terminal->title_changed)return false;
	if(title)*title=terminal->title;
	terminal->title_changed=false;
	return true;
}

bool gui_terminal_take_damage(gui_terminal*terminal,size_t*first,size_t*count){
	if(!terminal||!terminal->damage_valid)return false;
	if(first)*first=terminal->damage_first;
	if(count)*count=terminal->damage_last-terminal->damage_first;
	terminal->damage_valid=false,terminal->damage_first=terminal->damage_last=0;
	return true;
}

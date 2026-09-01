/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

extern int __wcwidth32(unsigned code);

static const gui_color gui_terminal_ansi_colors[16]={
	GUI_COLOR(0,0,0,255),GUI_COLOR(205,49,49,255),
	GUI_COLOR(13,188,121,255),GUI_COLOR(229,229,16,255),
	GUI_COLOR(36,114,200,255),GUI_COLOR(188,63,188,255),
	GUI_COLOR(17,168,205,255),GUI_COLOR(229,229,229,255),
	GUI_COLOR(102,102,102,255),GUI_COLOR(241,76,76,255),
	GUI_COLOR(35,209,139,255),GUI_COLOR(245,245,67,255),
	GUI_COLOR(59,142,234,255),GUI_COLOR(214,112,214,255),
	GUI_COLOR(41,184,219,255),GUI_COLOR(255,255,255,255),
};

static gui_color gui_terminal_default_palette_color(size_t index){
	if(index<16)return gui_terminal_ansi_colors[index];
	if(index<232){
		size_t value=index-16;
		uint8_t red=(uint8_t)(value/36),green=(uint8_t)((value/6)%6),blue=(uint8_t)(value%6);
		red=red?55+red*40:0,green=green?55+green*40:0,blue=blue?55+blue*40:0;
		return GUI_COLOR(red,green,blue,255);
	}
	index=8+(index-232)*10;
	return GUI_COLOR(index,index,index,255);
}

bool gui_terminal_valid(const gui_terminal*terminal){
	if(!terminal||!terminal->cells||!terminal->primary_cells||
		!terminal->columns||terminal->columns>GUI_TERMINAL_MAX_COLUMNS||
		!terminal->rows)return false;
	if(terminal->columns>SIZE_MAX/terminal->rows)return false;
	return terminal->cell_count>=terminal->columns*terminal->rows&&
		terminal->primary_cell_count>=terminal->columns*terminal->rows&&
		terminal->row_origin<terminal->rows&&terminal->cursor_column<terminal->columns&&
		terminal->cursor_row<terminal->rows&&terminal->scroll_top<terminal->scroll_bottom&&
		terminal->scroll_bottom<=terminal->rows;
}

int gui_terminal_set_response_handler(
	gui_terminal*terminal,gui_terminal_response_fn handler,void*opaque
){
	if(!gui_terminal_valid(terminal)){errno=EINVAL;return -1;}
	terminal->response=handler,terminal->response_opaque=opaque;
	return 0;
}

int gui_terminal_set_scrollback_handler(
	gui_terminal*terminal,gui_terminal_scrollback_fn handler,void*opaque
){
	if(!gui_terminal_valid(terminal)){errno=EINVAL;return -1;}
	terminal->scrollback=handler,terminal->scrollback_opaque=opaque;
	return 0;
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

static void gui_terminal_refresh_palette_cell(
	gui_terminal*terminal,gui_terminal_cell*cell
){
	if(cell->foreground_indexed)cell->foreground=terminal->palette[cell->foreground_index];
	if(cell->background_indexed)cell->background=terminal->palette[cell->background_index];
}

static void gui_terminal_refresh_palette(gui_terminal*terminal){
	size_t count=terminal->columns*terminal->rows;
	if(terminal->foreground_indexed)
		terminal->foreground=terminal->palette[terminal->foreground_index];
	if(terminal->background_indexed)
		terminal->background=terminal->palette[terminal->background_index];
	if(terminal->saved_foreground_indexed)
		terminal->saved_foreground=terminal->palette[terminal->saved_foreground_index];
	if(terminal->saved_background_indexed)
		terminal->saved_background=terminal->palette[terminal->saved_background_index];
	if(terminal->primary_state.saved_foreground_indexed)
		terminal->primary_state.saved_foreground=
			terminal->palette[terminal->primary_state.saved_foreground_index];
	if(terminal->primary_state.saved_background_indexed)
		terminal->primary_state.saved_background=
			terminal->palette[terminal->primary_state.saved_background_index];
	if(terminal->alternate_state.saved_foreground_indexed)
		terminal->alternate_state.saved_foreground=
			terminal->palette[terminal->alternate_state.saved_foreground_index];
	if(terminal->alternate_state.saved_background_indexed)
		terminal->alternate_state.saved_background=
			terminal->palette[terminal->alternate_state.saved_background_index];
	for(size_t index=0;index<count;index++)
		gui_terminal_refresh_palette_cell(terminal,&terminal->primary_cells[index]);
	if(terminal->alternate_cells)for(size_t index=0;index<count;index++)
		gui_terminal_refresh_palette_cell(terminal,&terminal->alternate_cells[index]);
	gui_terminal_damage(terminal,0,terminal->rows);
}

void gui_terminal_set_palette_color(gui_terminal*terminal,size_t index,gui_color color){
	if(index>=GUI_TERMINAL_PALETTE_COLORS)return;
	terminal->palette[index]=color;
	gui_terminal_refresh_palette(terminal);
}

void gui_terminal_reset_palette_color(gui_terminal*terminal,size_t index){
	if(index>=GUI_TERMINAL_PALETTE_COLORS)return;
	terminal->palette[index]=gui_terminal_default_palette_color(index);
	gui_terminal_refresh_palette(terminal);
}

void gui_terminal_reset_palette(gui_terminal*terminal){
	for(size_t index=0;index<GUI_TERMINAL_PALETTE_COLORS;index++)
		terminal->palette[index]=gui_terminal_default_palette_color(index);
	gui_terminal_refresh_palette(terminal);
}

static void gui_terminal_store_buffer_state(
	const gui_terminal*terminal,gui_terminal_buffer_state*state
){
	state->row_origin=terminal->row_origin;
	state->scroll_top=terminal->scroll_top;
	state->scroll_bottom=terminal->scroll_bottom;
	state->cursor_column=terminal->cursor_column;
	state->cursor_row=terminal->cursor_row;
	state->saved_column=terminal->saved_column;
	state->saved_row=terminal->saved_row;
	state->saved_foreground=terminal->saved_foreground;
	state->saved_background=terminal->saved_background;
	state->saved_attributes=terminal->saved_attributes;
	state->saved_foreground_index=terminal->saved_foreground_index;
	state->saved_background_index=terminal->saved_background_index;
	state->saved_foreground_indexed=terminal->saved_foreground_indexed;
	state->saved_background_indexed=terminal->saved_background_indexed;
	state->saved_origin_mode=terminal->saved_origin_mode;
	state->saved_autowrap=terminal->saved_autowrap;
	state->wrap_pending=terminal->wrap_pending;
	state->saved_wrap_pending=terminal->saved_wrap_pending;
	state->saved_g0_graphics=terminal->saved_g0_graphics;
	state->saved_g1_graphics=terminal->saved_g1_graphics;
	state->saved_use_g1=terminal->saved_use_g1;
}

static void gui_terminal_load_buffer_state(
	gui_terminal*terminal,const gui_terminal_buffer_state*state
){
	terminal->row_origin=state->row_origin;
	terminal->scroll_top=state->scroll_top;
	terminal->scroll_bottom=state->scroll_bottom;
	terminal->cursor_column=state->cursor_column;
	terminal->cursor_row=state->cursor_row;
	terminal->saved_column=state->saved_column;
	terminal->saved_row=state->saved_row;
	terminal->saved_foreground=state->saved_foreground;
	terminal->saved_background=state->saved_background;
	terminal->saved_attributes=state->saved_attributes;
	terminal->saved_foreground_index=state->saved_foreground_index;
	terminal->saved_background_index=state->saved_background_index;
	terminal->saved_foreground_indexed=state->saved_foreground_indexed;
	terminal->saved_background_indexed=state->saved_background_indexed;
	terminal->saved_origin_mode=state->saved_origin_mode;
	terminal->saved_autowrap=state->saved_autowrap;
	terminal->wrap_pending=state->wrap_pending;
	terminal->saved_wrap_pending=state->saved_wrap_pending;
	terminal->saved_g0_graphics=state->saved_g0_graphics;
	terminal->saved_g1_graphics=state->saved_g1_graphics;
	terminal->saved_use_g1=state->saved_use_g1;
}

static void gui_terminal_reset_buffer_state(
	gui_terminal*terminal,gui_terminal_buffer_state*state
){
	*state=(gui_terminal_buffer_state){
		.scroll_bottom=terminal->rows,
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
		.foreground_index=terminal->foreground_index,
		.background_index=terminal->background_index,
		.foreground_indexed=terminal->foreground_indexed,
		.background_indexed=terminal->background_indexed,
	};
}

static bool gui_terminal_wide_lead(const gui_terminal_cell*cell){
	return cell&&!cell->continuation&&__wcwidth32(cell->code)==2;
}

static void gui_terminal_normalize_row(gui_terminal*terminal,size_t row){
	for(size_t column=0;column<terminal->columns;column++){
		gui_terminal_cell*cell=gui_terminal_cell_mutable(terminal,column,row);
		if(cell->continuation){
			if(!column||!gui_terminal_wide_lead(
				gui_terminal_cell_mutable(terminal,column-1,row)
			))gui_terminal_blank_cell(terminal,column,row);
			continue;
		}
		if(gui_terminal_wide_lead(cell)&&
			(column+1>=terminal->columns||
			 !gui_terminal_cell_mutable(terminal,column+1,row)->continuation))
			gui_terminal_blank_cell(terminal,column,row);
	}
}

static void gui_terminal_align_cursor(gui_terminal*terminal){
	if(terminal->cursor_column&&gui_terminal_cell_mutable(
		terminal,terminal->cursor_column,terminal->cursor_row
	)->continuation)terminal->cursor_column--;
}

static void gui_terminal_append_combining(gui_terminal*terminal,uint32_t code){
	size_t column=terminal->cursor_column;
	gui_terminal_cell*cell;
	bool use_current=terminal->wrap_pending||
		(!terminal->autowrap&&column+1==terminal->columns);
	if(!use_current){
		if(!column)return;
		column--;
	}
	cell=gui_terminal_cell_mutable(terminal,column,terminal->cursor_row);
	if(cell->continuation){
		if(!column)return;
		cell=gui_terminal_cell_mutable(terminal,--column,terminal->cursor_row);
	}
	if(cell->combining_count>=GUI_TERMINAL_MAX_COMBINING)return;
	cell->combining[cell->combining_count++]=code;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
}

void gui_terminal_clear_columns(
	gui_terminal*terminal,size_t row,size_t first,size_t last
){
	if(first>terminal->columns)first=terminal->columns;
	if(last>terminal->columns)last=terminal->columns;
	if(first<last){
		if(first&&gui_terminal_cell_mutable(terminal,first,row)->continuation)first--;
		if(last<terminal->columns&&
			gui_terminal_cell_mutable(terminal,last,row)->continuation)last++;
	}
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
	terminal->wrap_pending=false;
	terminal->row_origin=0;
	gui_terminal_clear_rows(terminal,0,terminal->rows);
	if(home)terminal->cursor_column=0,terminal->cursor_row=0;
	gui_terminal_damage(terminal,0,terminal->rows);
}

static void gui_terminal_copy_row(gui_terminal*terminal,size_t destination,size_t source){
	gui_terminal_cell*target=gui_terminal_cell_mutable(terminal,0,destination);
	const gui_terminal_cell*origin=gui_terminal_cell_at(terminal,0,source);
	memcpy(target,origin,terminal->columns*sizeof(*target));
}

static void gui_terminal_copy_cell(
	gui_terminal*terminal,size_t row,size_t destination,size_t source
){
	*gui_terminal_cell_mutable(terminal,destination,row)=
		*gui_terminal_cell_mutable(terminal,source,row);
}

void gui_terminal_insert_characters(gui_terminal*terminal,size_t count){
	size_t available;
	terminal->wrap_pending=false;
	if(!count)return;
	gui_terminal_align_cursor(terminal);
	available=terminal->columns-terminal->cursor_column;
	if(count>available)count=available;
	for(size_t column=terminal->columns-count;column>terminal->cursor_column;column--)
		gui_terminal_copy_cell(terminal,terminal->cursor_row,column+count-1,column-1);
	gui_terminal_clear_columns(
		terminal,terminal->cursor_row,terminal->cursor_column,
		terminal->cursor_column+count
	);
	gui_terminal_normalize_row(terminal,terminal->cursor_row);
}

void gui_terminal_delete_characters(gui_terminal*terminal,size_t count){
	size_t available;
	terminal->wrap_pending=false;
	if(!count)return;
	gui_terminal_align_cursor(terminal);
	available=terminal->columns-terminal->cursor_column;
	if(count>available)count=available;
	if(count<available&&gui_terminal_cell_mutable(
		terminal,terminal->cursor_column+count,terminal->cursor_row
	)->continuation)count++;
	for(size_t column=terminal->cursor_column;column+count<terminal->columns;column++)
		gui_terminal_copy_cell(terminal,terminal->cursor_row,column,column+count);
	gui_terminal_clear_columns(
		terminal,terminal->cursor_row,terminal->columns-count,terminal->columns
	);
	gui_terminal_normalize_row(terminal,terminal->cursor_row);
}

void gui_terminal_erase_characters(gui_terminal*terminal,size_t count){
	size_t available=terminal->columns-terminal->cursor_column;
	terminal->wrap_pending=false;
	if(count>available)count=available;
	gui_terminal_clear_columns(
		terminal,terminal->cursor_row,terminal->cursor_column,
		terminal->cursor_column+count
	);
}

void gui_terminal_insert_lines(gui_terminal*terminal,size_t count){
	size_t available;
	terminal->wrap_pending=false;
	if(terminal->cursor_row<terminal->scroll_top||
		terminal->cursor_row>=terminal->scroll_bottom||!count)return;
	available=terminal->scroll_bottom-terminal->cursor_row;
	if(count>available)count=available;
	for(size_t row=terminal->scroll_bottom-count;row>terminal->cursor_row;row--)
		gui_terminal_copy_row(terminal,row+count-1,row-1);
	gui_terminal_clear_rows(terminal,terminal->cursor_row,terminal->cursor_row+count);
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->scroll_bottom);
}

void gui_terminal_delete_lines(gui_terminal*terminal,size_t count){
	size_t available;
	terminal->wrap_pending=false;
	if(terminal->cursor_row<terminal->scroll_top||
		terminal->cursor_row>=terminal->scroll_bottom||!count)return;
	available=terminal->scroll_bottom-terminal->cursor_row;
	if(count>available)count=available;
	for(size_t row=terminal->cursor_row;row+count<terminal->scroll_bottom;row++)
		gui_terminal_copy_row(terminal,row,row+count);
	gui_terminal_clear_rows(terminal,terminal->scroll_bottom-count,terminal->scroll_bottom);
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->scroll_bottom);
}

static bool gui_terminal_has_tab_stop(const gui_terminal*terminal,size_t column){
	return (terminal->tab_stops[column/64]&(UINT64_C(1)<<(column%64)))!=0;
}

void gui_terminal_set_tab_stop(gui_terminal*terminal,size_t column,bool enabled){
	uint64_t mask;
	if(column>=terminal->columns)return;
	mask=UINT64_C(1)<<(column%64);
	if(enabled)terminal->tab_stops[column/64]|=mask;
	else terminal->tab_stops[column/64]&=~mask;
}

void gui_terminal_clear_tab_stops(gui_terminal*terminal){
	for(size_t word=0;word<GUI_TERMINAL_TAB_STOP_WORDS;word++)terminal->tab_stops[word]=0;
}

static void gui_terminal_reset_tab_stops(gui_terminal*terminal){
	gui_terminal_clear_tab_stops(terminal);
	for(size_t column=8;column<terminal->columns;column+=8)
		gui_terminal_set_tab_stop(terminal,column,true);
}

void gui_terminal_tab_forward(gui_terminal*terminal,size_t count){
	terminal->wrap_pending=false;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	while(count--){
		size_t column=terminal->cursor_column+1;
		while(column<terminal->columns&&!gui_terminal_has_tab_stop(terminal,column))column++;
		terminal->cursor_column=column<terminal->columns?column:terminal->columns-1;
		if(column==terminal->columns)break;
	}
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
}

void gui_terminal_tab_backward(gui_terminal*terminal,size_t count){
	terminal->wrap_pending=false;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	while(count--){
		size_t column=terminal->cursor_column;
		while(column){
			column--;
			if(gui_terminal_has_tab_stop(terminal,column))break;
		}
		terminal->cursor_column=column;
		if(!column)break;
	}
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
}

void gui_terminal_scroll_up(gui_terminal*terminal,size_t rows){
	size_t height=terminal->scroll_bottom-terminal->scroll_top;
	terminal->wrap_pending=false;
	if(!rows)return;
	if(rows>height)rows=height;
	if(!terminal->scroll_top&&terminal->scroll_bottom==terminal->rows){
		if(terminal->scrollback)for(size_t row=0;row<rows;row++)
			terminal->scrollback(
				terminal->scrollback_opaque,terminal,
				gui_terminal_cell_mutable(terminal,0,row)
			);
		size_t remaining=terminal->rows-terminal->row_origin;
		terminal->row_origin=rows>=remaining?rows-remaining:terminal->row_origin+rows;
		terminal->scroll_sequence+=rows;
	}else for(size_t row=terminal->scroll_top;row+rows<terminal->scroll_bottom;row++)
		gui_terminal_copy_row(terminal,row,row+rows);
	gui_terminal_clear_rows(terminal,terminal->scroll_bottom-rows,terminal->scroll_bottom);
	gui_terminal_damage(terminal,terminal->scroll_top,terminal->scroll_bottom);
}

void gui_terminal_scroll_down(gui_terminal*terminal,size_t rows){
	size_t height=terminal->scroll_bottom-terminal->scroll_top;
	terminal->wrap_pending=false;
	if(!rows)return;
	if(rows>height)rows=height;
	if(!terminal->scroll_top&&terminal->scroll_bottom==terminal->rows){
		if(terminal->row_origin>=rows)terminal->row_origin-=rows;
		else terminal->row_origin=terminal->rows-(rows-terminal->row_origin);
	}else for(size_t row=terminal->scroll_bottom-rows;row>terminal->scroll_top;row--)
		gui_terminal_copy_row(terminal,row+rows-1,row-1);
	gui_terminal_clear_rows(terminal,terminal->scroll_top,terminal->scroll_top+rows);
	gui_terminal_damage(terminal,terminal->scroll_top,terminal->scroll_bottom);
}

void gui_terminal_linefeed(gui_terminal*terminal){
	terminal->wrap_pending=false;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	if(terminal->cursor_row+1==terminal->scroll_bottom)gui_terminal_scroll_up(terminal,1);
	else if(terminal->cursor_row+1<terminal->rows)terminal->cursor_row++;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
}

void gui_terminal_reverse_index(gui_terminal*terminal){
	terminal->wrap_pending=false;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	if(terminal->cursor_row==terminal->scroll_top)gui_terminal_scroll_down(terminal,1);
	else if(terminal->cursor_row)terminal->cursor_row--;
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
}

void gui_terminal_put(gui_terminal*terminal,uint32_t code){
	gui_terminal_cell*cell,*continuation;
	uint32_t stored_code=code;
	size_t width;
	int display_width;
	if(code>0x10ffffU)return;
	display_width=__wcwidth32(code);
	if(!display_width){
		if(code)gui_terminal_append_combining(terminal,code);
		return;
	}
	if(display_width<0)return;
	width=display_width>1?2U:1U;
	terminal->last_graphic_code=code;
	if(terminal->wrap_pending){
		terminal->wrap_pending=false;
		if(terminal->autowrap){
			terminal->cursor_column=0;
			gui_terminal_linefeed(terminal);
		}
	}
	gui_terminal_align_cursor(terminal);
	if(width>terminal->columns-terminal->cursor_column){
		if(terminal->autowrap&&terminal->columns>1){
			terminal->cursor_column=0;
			gui_terminal_linefeed(terminal);
		}else stored_code=0xfffdU,width=1;
	}
	if(terminal->insert_mode)gui_terminal_insert_characters(terminal,width);
	gui_terminal_clear_columns(
		terminal,terminal->cursor_row,terminal->cursor_column,
		terminal->cursor_column+width
	);
	cell=gui_terminal_cell_mutable(
		terminal,terminal->cursor_column,terminal->cursor_row
	);
	*cell=(gui_terminal_cell){
		.code=stored_code,
		.foreground=terminal->foreground,
		.background=terminal->background,
		.attributes=terminal->attributes,
		.foreground_index=terminal->foreground_index,
		.background_index=terminal->background_index,
		.foreground_indexed=terminal->foreground_indexed,
		.background_indexed=terminal->background_indexed,
	};
	if(width==2){
		continuation=gui_terminal_cell_mutable(
			terminal,terminal->cursor_column+1,terminal->cursor_row
		);
		*continuation=*cell;
		continuation->code=0,continuation->continuation=true;
	}
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	if(terminal->cursor_column+width<terminal->columns)terminal->cursor_column+=width;
	else terminal->cursor_column=terminal->columns-1,terminal->wrap_pending=terminal->autowrap;
}

int gui_terminal_set_cursor(gui_terminal*terminal,size_t column,size_t row){
	if(!gui_terminal_valid(terminal)||column>=terminal->columns||row>=terminal->rows){
		errno=EINVAL;
		return -1;
	}
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	terminal->cursor_column=column,terminal->cursor_row=row;
	terminal->wrap_pending=false;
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
	if(!terminal||!cells||!columns||columns>GUI_TERMINAL_MAX_COLUMNS||!rows||
		columns>SIZE_MAX/rows||
		cell_count<columns*rows){errno=EINVAL;return -1;}
	*terminal=(gui_terminal){
		.cells=cells,
		.cell_count=cell_count,
		.primary_cells=cells,
		.primary_cell_count=cell_count,
		.columns=columns,
		.rows=rows,
		.scroll_bottom=rows,
		.default_foreground=GUI_COLOR(229,229,229,255),
		.default_background=GUI_COLOR_BLACK,
		.cursor_visible=true,
		.autowrap=true,
	};
	return gui_terminal_reset(terminal);
}

int gui_terminal_reset(gui_terminal*terminal){
	if(!gui_terminal_valid(terminal)){errno=EINVAL;return -1;}
	for(size_t index=0;index<GUI_TERMINAL_PALETTE_COLORS;index++)
		terminal->palette[index]=gui_terminal_default_palette_color(index);
	terminal->cells=terminal->primary_cells;
	terminal->cell_count=terminal->primary_cell_count;
	terminal->alternate_active=false;
	terminal->foreground=terminal->default_foreground;
	terminal->background=terminal->default_background;
	terminal->foreground_indexed=terminal->background_indexed=false;
	terminal->attributes=0,terminal->parser_state=GUI_TERMINAL_PARSE_TEXT;
	terminal->utf8_length=terminal->utf8_expected=0;
	terminal->csi_count=0,terminal->csi_intermediate=0;
	terminal->csi_private=false,terminal->csi_invalid=false;
	terminal->last_graphic_code=0;
	terminal->osc_command=0,terminal->osc_length=0;
	terminal->osc_has_command=false,terminal->osc_command_complete=false;
	terminal->osc_overflow=false,terminal->title_changed=false;
	terminal->cursor_visible=true,terminal->application_cursor_keys=false;
	terminal->application_keypad=false,terminal->reverse_video=false;
	terminal->origin_mode=false,terminal->autowrap=true;
	terminal->insert_mode=false,terminal->wrap_pending=false;
	terminal->saved_wrap_pending=false;
	terminal->g0_graphics=false,terminal->g1_graphics=false,terminal->use_g1=false;
	terminal->focus_reporting=false,terminal->bracketed_paste=false;
	terminal->mouse_mode=GUI_TERMINAL_MOUSE_DISABLED,terminal->mouse_sgr=false;
	gui_terminal_reset_tab_stops(terminal);
	gui_terminal_reset_buffer_state(terminal,&terminal->primary_state);
	gui_terminal_reset_buffer_state(terminal,&terminal->alternate_state);
	gui_terminal_load_buffer_state(terminal,&terminal->primary_state);
	gui_terminal_fill_buffer(terminal,terminal->primary_cells);
	if(terminal->alternate_cells)gui_terminal_fill_buffer(terminal,terminal->alternate_cells);
	gui_terminal_damage(terminal,0,terminal->rows);
	return 0;
}

void gui_terminal_soft_reset(gui_terminal*terminal){
	gui_terminal_damage(terminal,terminal->cursor_row,terminal->cursor_row+1);
	terminal->foreground=terminal->default_foreground;
	terminal->background=terminal->default_background,terminal->attributes=0;
	terminal->foreground_indexed=terminal->background_indexed=false;
	terminal->scroll_top=0,terminal->scroll_bottom=terminal->rows;
	terminal->cursor_column=terminal->cursor_row=0;
	terminal->saved_column=terminal->saved_row=0;
	terminal->saved_foreground=terminal->default_foreground;
	terminal->saved_background=terminal->default_background,terminal->saved_attributes=0;
	terminal->saved_foreground_indexed=terminal->saved_background_indexed=false;
	terminal->cursor_visible=true,terminal->application_cursor_keys=false;
	terminal->application_keypad=false,terminal->reverse_video=false;
	terminal->origin_mode=false;
	terminal->autowrap=true,terminal->insert_mode=false,terminal->wrap_pending=false;
	terminal->saved_origin_mode=false,terminal->saved_autowrap=true;
	terminal->saved_wrap_pending=false;
	terminal->g0_graphics=false,terminal->g1_graphics=false,terminal->use_g1=false;
	terminal->saved_g0_graphics=false,terminal->saved_g1_graphics=false;
	terminal->saved_use_g1=false,terminal->last_graphic_code=0;
	terminal->focus_reporting=false,terminal->bracketed_paste=false;
	terminal->mouse_mode=GUI_TERMINAL_MOUSE_DISABLED,terminal->mouse_sgr=false;
	gui_terminal_damage(terminal,0,terminal->rows);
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

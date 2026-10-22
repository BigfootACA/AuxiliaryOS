/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

static bool terminal_multiply_size(size_t first,size_t second,size_t*result){
	if(first&&second>SIZE_MAX/first)return false;
	*result=first*second;
	return true;
}

static gui_terminal_cell terminal_blank_cell(const gui_terminal*screen){
	return (gui_terminal_cell){
		.code=' ',
		.foreground=screen->default_foreground,
		.background=screen->default_background,
	};
}

static void terminal_fill_cells(
	gui_terminal_cell*cells,size_t count,gui_terminal_cell value
){
	for(size_t index=0;index<count;index++)cells[index]=value;
}

static void terminal_history_push(terminal_app*app,const gui_terminal_cell*row);

static void terminal_capture_scrollback(
	void*opaque,const gui_terminal*screen,const gui_terminal_cell*row
){
	terminal_app*app=opaque;
	if(screen==&app->screen&&!screen->alternate_active)
		terminal_history_push(app,row);
}

static int terminal_queue_response(void*opaque,const void*data,size_t length){
	return terminal_app_queue_input(opaque,data,length);
}

static const gui_terminal_cell*terminal_history_row(
	const terminal_app*app,size_t offset
){
	if(!app->history_cells||offset>=app->history_count)return NULL;
	return app->history_cells+((app->history_start+offset)%app->history_capacity)*app->screen.columns;
}

static void terminal_history_append_to(
	gui_terminal_cell*cells,size_t capacity,size_t columns,
	size_t*start,size_t*count,const gui_terminal_cell*source,size_t source_columns,
	gui_terminal_cell blank
){
	size_t row,copy=columns<source_columns?columns:source_columns;
	gui_terminal_cell*destination;
	if(!capacity)return;
	if(*count<capacity)row=(*start+(*count)++)%capacity;
	else row=*start,*start=(*start+1)%capacity;
	destination=cells+row*columns;
	terminal_fill_cells(destination,columns,blank);
	memcpy(destination,source,copy*sizeof(*destination));
	if(copy&&copy<source_columns&&source[copy].continuation)destination[copy-1]=blank;
}

static gui_terminal_buffer_state terminal_buffer_state(
	const gui_terminal*screen,bool alternate
){
	gui_terminal_buffer_state state=alternate?
		screen->alternate_state:screen->primary_state;
	if(screen->alternate_active==alternate){
		state.row_origin=screen->row_origin;
		state.scroll_top=screen->scroll_top;
		state.scroll_bottom=screen->scroll_bottom;
		state.cursor_column=screen->cursor_column;
		state.cursor_row=screen->cursor_row;
		state.saved_column=screen->saved_column;
		state.saved_row=screen->saved_row;
		state.saved_foreground=screen->saved_foreground;
		state.saved_background=screen->saved_background;
		state.saved_attributes=screen->saved_attributes;
		state.saved_foreground_index=screen->saved_foreground_index;
		state.saved_background_index=screen->saved_background_index;
		state.saved_foreground_indexed=screen->saved_foreground_indexed;
		state.saved_background_indexed=screen->saved_background_indexed;
		state.saved_origin_mode=screen->saved_origin_mode;
		state.saved_autowrap=screen->saved_autowrap;
		state.wrap_pending=screen->wrap_pending;
		state.saved_wrap_pending=screen->saved_wrap_pending;
		state.saved_g0_graphics=screen->saved_g0_graphics;
		state.saved_g1_graphics=screen->saved_g1_graphics;
		state.saved_use_g1=screen->saved_use_g1;
	}
	return state;
}

static const gui_terminal_cell*terminal_buffer_row(
	const gui_terminal*screen,bool alternate,size_t row
){
	gui_terminal_buffer_state state=terminal_buffer_state(screen,alternate);
	const gui_terminal_cell*cells=alternate?
		screen->alternate_cells:screen->primary_cells;
	if(!cells||row>=screen->rows)return NULL;
	return cells+((state.row_origin+row)%screen->rows)*screen->columns;
}

const gui_terminal_cell*terminal_line_at(
	const terminal_app*app,uint64_t sequence
){
	uint64_t oldest=app->history_sequence-app->history_count;
	if(sequence<oldest)return NULL;
	if(sequence<app->history_sequence)
		return terminal_history_row(app,(size_t)(sequence-oldest));
	sequence-=app->history_sequence;
	if(sequence>=app->screen.rows)return NULL;
	return gui_terminal_cell_at(&app->screen,0,(size_t)sequence);
}

static void terminal_adjust_buffer_state(
	gui_terminal_buffer_state*state,size_t columns,size_t rows,
	size_t old_columns,size_t old_rows,size_t removed_rows,bool origin_mode
){
	bool full_region=!state->scroll_top&&state->scroll_bottom==old_rows;
	bool pending=state->wrap_pending,saved_pending=state->saved_wrap_pending;
	state->row_origin=0;
	if(full_region)state->scroll_top=0,state->scroll_bottom=rows;
	else{
		state->scroll_top=state->scroll_top>removed_rows?
			state->scroll_top-removed_rows:0;
		state->scroll_bottom=state->scroll_bottom>removed_rows?
			state->scroll_bottom-removed_rows:0;
		if(state->scroll_bottom>rows)state->scroll_bottom=rows;
		if(state->scroll_top>=state->scroll_bottom||
			(rows>1&&state->scroll_bottom-state->scroll_top<2))
			state->scroll_top=0,state->scroll_bottom=rows;
	}
	if(pending&&columns>old_columns&&state->cursor_column+1==old_columns){
		state->cursor_column=old_columns;
		state->wrap_pending=false;
	}else{
		if(state->cursor_column>=columns)state->cursor_column=columns-1;
		state->wrap_pending=pending&&state->cursor_column+1==columns;
	}
	if(saved_pending&&columns>old_columns&&state->saved_column+1==old_columns){
		state->saved_column=old_columns;
		state->saved_wrap_pending=false;
	}else{
		if(state->saved_column>=columns)state->saved_column=columns-1;
		state->saved_wrap_pending=saved_pending&&state->saved_column+1==columns;
	}
	state->cursor_row=state->cursor_row>removed_rows?
		state->cursor_row-removed_rows:0;
	if(state->cursor_row>=rows)state->cursor_row=rows-1;
	state->saved_row=state->saved_row>removed_rows?
		state->saved_row-removed_rows:0;
	if(state->saved_row>=rows)state->saved_row=rows-1;
	if(origin_mode){
		if(state->cursor_row<state->scroll_top)state->cursor_row=state->scroll_top;
		if(state->cursor_row>=state->scroll_bottom)state->cursor_row=state->scroll_bottom-1;
	}
	if(state->saved_origin_mode){
		if(state->saved_row<state->scroll_top)state->saved_row=state->scroll_top;
		if(state->saved_row>=state->scroll_bottom)state->saved_row=state->scroll_bottom-1;
	}
}

static void terminal_load_active_state(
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

static void terminal_copy_tab_stops(
	gui_terminal*destination,const gui_terminal*source
){
	size_t columns=destination->columns<source->columns?
		destination->columns:source->columns;
	size_t words=columns/64,remainder=columns%64;
	for(size_t word=0;word<words;word++)
		destination->tab_stops[word]=source->tab_stops[word];
	if(remainder){
		uint64_t mask=(UINT64_C(1)<<remainder)-1;
		destination->tab_stops[words]=
			(destination->tab_stops[words]&~mask)|(source->tab_stops[words]&mask);
	}
}

static void terminal_copy_parser_state(
	gui_terminal*destination,const gui_terminal*source,size_t removed_rows
){
	gui_terminal_buffer_state primary=terminal_buffer_state(source,false);
	gui_terminal_buffer_state alternate=terminal_buffer_state(source,true);
	destination->default_foreground=source->default_foreground;
	destination->default_background=source->default_background;
	destination->foreground=source->foreground;
	destination->background=source->background;
	memcpy(destination->palette,source->palette,sizeof(destination->palette));
	destination->attributes=source->attributes;
	destination->foreground_index=source->foreground_index;
	destination->background_index=source->background_index;
	destination->foreground_indexed=source->foreground_indexed;
	destination->background_indexed=source->background_indexed;
	destination->parser_state=source->parser_state;
	destination->utf8_length=source->utf8_length;
	destination->utf8_expected=source->utf8_expected;
	memcpy(destination->utf8,source->utf8,sizeof(destination->utf8));
	destination->csi_count=source->csi_count;
	destination->csi_intermediate=source->csi_intermediate;
	memcpy(
		destination->csi_parameters,source->csi_parameters,
		sizeof(destination->csi_parameters)
	);
	destination->csi_private=source->csi_private;
	destination->csi_invalid=source->csi_invalid;
	destination->last_graphic_code=source->last_graphic_code;
	destination->osc_command=source->osc_command;
	destination->osc_length=source->osc_length;
	memcpy(destination->osc_buffer,source->osc_buffer,sizeof(destination->osc_buffer));
	memcpy(destination->title,source->title,sizeof(destination->title));
	destination->osc_has_command=source->osc_has_command;
	destination->osc_command_complete=source->osc_command_complete;
	destination->osc_overflow=source->osc_overflow;
	destination->title_changed=source->title_changed;
	destination->cursor_visible=source->cursor_visible;
	destination->application_cursor_keys=source->application_cursor_keys;
	destination->application_keypad=source->application_keypad;
	destination->reverse_video=source->reverse_video;
	destination->origin_mode=source->origin_mode;
	destination->autowrap=source->autowrap;
	destination->insert_mode=source->insert_mode;
	destination->g0_graphics=source->g0_graphics;
	destination->g1_graphics=source->g1_graphics;
	destination->use_g1=source->use_g1;
	destination->focus_reporting=source->focus_reporting;
	destination->bracketed_paste=source->bracketed_paste;
	destination->mouse_mode=source->mouse_mode;
	destination->mouse_sgr=source->mouse_sgr;
	destination->scroll_sequence=source->scroll_sequence;
	terminal_copy_tab_stops(destination,source);
	terminal_adjust_buffer_state(
		&primary,destination->columns,destination->rows,
		source->columns,source->rows,removed_rows,source->origin_mode
	);
	terminal_adjust_buffer_state(
		&alternate,destination->columns,destination->rows,
		source->columns,source->rows,removed_rows,source->origin_mode
	);
	destination->primary_state=primary,destination->alternate_state=alternate;
	destination->alternate_active=source->alternate_active;
	if(destination->alternate_active){
		destination->cells=destination->alternate_cells;
		destination->cell_count=destination->alternate_cell_count;
		terminal_load_active_state(destination,&alternate);
	}else terminal_load_active_state(destination,&primary);
	destination->damage_valid=true;
	destination->damage_first=0,destination->damage_last=destination->rows;
}

int terminal_app_resize_screen(
	terminal_app*app,size_t columns,size_t rows
){
	gui_terminal next;
	gui_terminal_cell*new_cells=NULL,*new_alternate=NULL,*new_view=NULL;
	gui_terminal_cell*new_history=NULL;
	size_t cell_count,history_cells,history_start=0,history_count=0;
	size_t old_columns=app&&app->screen_cells?app->screen.columns:0;
	size_t old_rows=app&&app->screen_cells?app->screen.rows:0,removed_rows=0,copy_rows=0,cursor_row;
	uint64_t history_sequence;
	gui_terminal_cell blank;
	if(!app||!app->initialized||!columns||!rows||columns>TERMINAL_MAX_COLUMNS||rows>TERMINAL_MAX_ROWS){
		errno=EINVAL;
		return -1;
	}
	if(!terminal_multiply_size(columns,rows,&cell_count)||
		!terminal_multiply_size(app->history_capacity,columns,&history_cells)||
		cell_count>SIZE_MAX/sizeof(*new_cells)||
		history_cells>SIZE_MAX/sizeof(*new_history)){
		errno=EOVERFLOW;
		return -1;
	}
	if(!(new_cells=malloc(cell_count*sizeof(*new_cells)))||
		!(new_alternate=malloc(cell_count*sizeof(*new_alternate)))||
		!(new_view=malloc(cell_count*sizeof(*new_view)))||
		(history_cells&&!(new_history=malloc(history_cells*sizeof(*new_history)))))goto fail;
	if(gui_terminal_init(&next,new_cells,cell_count,columns,rows)<0)goto fail;
	if(gui_terminal_set_alternate_buffer(&next,new_alternate,cell_count)<0)goto fail;
	if(gui_terminal_set_scrollback_handler(&next,terminal_capture_scrollback,app)<0)goto fail;
	if(gui_terminal_set_response_handler(&next,terminal_queue_response,app)<0)goto fail;
	/* The new buffer starts in the palette's colours, blank cells included. */
	terminal_app_apply_palette_to(&next,&app->theme);
	blank=terminal_blank_cell(&next);
	terminal_fill_cells(new_cells,cell_count,blank);
	terminal_fill_cells(new_alternate,cell_count,blank);
	history_sequence=app->history_sequence;
	if(app->screen_cells){
		size_t keep=app->history_count<app->history_capacity?
			app->history_count:app->history_capacity;
		for(size_t index=app->history_count-keep;index<app->history_count;index++)
			terminal_history_append_to(
				new_history,app->history_capacity,columns,&history_start,&history_count,
				terminal_history_row(app,index),old_columns,blank
			);
		/*
		 * A shorter screen loses the rows below the cursor first, as other
		 * terminals do: only rows the cursor's line would push off the top go
		 * to the scrollback, so a passing shrink leaves the prompt in place.
		 */
		cursor_row=terminal_buffer_state(&app->screen,false).cursor_row;
		removed_rows=cursor_row>=rows?cursor_row+1-rows:0;
		for(size_t row=0;row<removed_rows;row++){
			const gui_terminal_cell*source=terminal_buffer_row(&app->screen,false,row);
			if(!source)continue;
			terminal_history_append_to(
				new_history,app->history_capacity,columns,&history_start,&history_count,
				source,old_columns,blank
			);
			history_sequence++;
		}
		copy_rows=old_rows-removed_rows;
		if(copy_rows>rows)copy_rows=rows;
		for(size_t row=0;row<copy_rows;row++){
			size_t copy=old_columns<columns?old_columns:columns;
			const gui_terminal_cell*primary=terminal_buffer_row(
				&app->screen,false,row+removed_rows
			);
			const gui_terminal_cell*alternate=terminal_buffer_row(
				&app->screen,true,row+removed_rows
			);
			if(primary)memcpy(new_cells+row*columns,primary,copy*sizeof(*new_cells));
			if(primary&&copy&&copy<old_columns&&primary[copy].continuation)
				new_cells[row*columns+copy-1]=blank;
			if(alternate)memcpy(
				new_alternate+row*columns,alternate,copy*sizeof(*new_alternate)
			);
			if(alternate&&copy&&copy<old_columns&&alternate[copy].continuation)
				new_alternate[row*columns+copy-1]=blank;
		}
		terminal_copy_parser_state(&next,&app->screen,removed_rows);
	}
	free(app->screen_cells),free(app->alternate_cells),free(app->view_cells);
	free(app->history_cells);
	app->screen=next,app->screen_cells=new_cells,app->alternate_cells=new_alternate;
	app->view_cells=new_view;
	app->history_cells=new_history;
	app->history_start=history_start,app->history_count=history_count;
	app->history_sequence=history_sequence;
	if(app->view_offset){
		if(removed_rows>SIZE_MAX-app->view_offset)app->view_offset=history_count;
		else app->view_offset+=removed_rows;
		if(app->view_offset>history_count)app->view_offset=history_count;
	}
	if(!terminal_selection_available(app))terminal_app_selection_cancel(app);
	if(terminal_app_search_refresh(app)<0)return -1;
	app->dirty=true;
	return 0;
fail:
	free(new_cells),free(new_alternate),free(new_view),free(new_history);
	if(!errno)errno=ENOMEM;
	return -1;
}

static void terminal_history_push(terminal_app*app,const gui_terminal_cell*row){
	gui_terminal_cell blank=terminal_blank_cell(&app->screen);
	terminal_history_append_to(
		app->history_cells,app->history_capacity,app->screen.columns,
		&app->history_start,&app->history_count,row,app->screen.columns,blank
	);
	app->history_sequence++;
	if(app->view_offset<app->history_count&&app->view_offset)app->view_offset++;
	if(app->view_offset>app->history_count)app->view_offset=app->history_count;
}

static int terminal_apply_title(terminal_app*app){
	const char*title;
	size_t length;
	if(!gui_terminal_take_title(&app->screen,&title))return 0;
	length=strlen(title);
	memcpy(app->title,title,length+1);
	app->title_is_default=false;
	if(app->window_alive&&(app->client->caps.features&WINDOW_FEATURE_TITLE))
		return gui_window_client_set_title(app->client,app->title);
	return 0;
}

int terminal_app_feed_output(
	terminal_app*app,const void*data,size_t length
){
	const uint8_t*bytes=data;
	if(!app||!app->screen_cells||(!data&&length)){errno=EINVAL;return -1;}
	for(size_t index=0;index<length;index++){
		bool alternate=app->screen.alternate_active;
		uint64_t history_sequence=app->history_sequence;
		if(gui_terminal_feed(&app->screen,bytes+index,1)<0){
			if(index)app->dirty=true;
			return -1;
		}
		if(alternate!=app->screen.alternate_active){
			app->view_offset=0;
			terminal_app_selection_cancel(app);
		}
		if(history_sequence!=app->history_sequence&&!terminal_selection_available(app))
			terminal_app_selection_cancel(app);
		if(terminal_apply_title(app)<0)return -1;
	}
	if(length&&terminal_app_search_refresh(app)<0)return -1;
	if(length)app->dirty=true;
	return 0;
}

int terminal_app_scroll(terminal_app*app,int64_t rows){
	size_t next;
	if(!app||!app->screen_cells){errno=EINVAL;return -1;}
	if(app->screen.alternate_active)return 0;
	next=app->view_offset;
	if(rows>0){
		uint64_t amount=(uint64_t)rows;
		if(amount>app->history_count-next)next=app->history_count;
		else next+=(size_t)amount;
	}else if(rows<0){
		uint64_t amount=(uint64_t)(-(rows+1))+1;
		next=amount>next?0:next-(size_t)amount;
	}
	if(next!=app->view_offset)app->view_offset=next,app->dirty=true;
	return 0;
}

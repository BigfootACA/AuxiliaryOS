/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>

static bool terminal_selection_point_less(
	terminal_selection_point first,terminal_selection_point second
){
	return first.line<second.line||
		(first.line==second.line&&first.column<second.column);
}

static bool terminal_selection_point_valid(
	const terminal_app*app,terminal_selection_point point
){
	uint64_t oldest,last;
	if(!app||!app->screen_cells||!app->screen.columns||!app->screen.rows||
		!app->selection_valid||point.column>=app->screen.columns)return false;
	oldest=app->history_sequence-app->history_count;
	if(point.line<oldest)return false;
	if(app->history_sequence>UINT64_MAX-(app->screen.rows-1))return false;
	last=app->history_sequence+app->screen.rows-1;
	return point.line<=last;
}

bool terminal_selection_available(const terminal_app*app){
	return app&&terminal_selection_point_valid(app,app->selection_anchor)&&
		terminal_selection_point_valid(app,app->selection_focus);
}

void terminal_selection_bounds(
	const terminal_app*app,terminal_selection_point*first,
	terminal_selection_point*last
){
	if(!first||!last)return;
	if(!app||terminal_selection_point_less(app->selection_focus,app->selection_anchor))
		*first=app?app->selection_focus:(terminal_selection_point){0},
		*last=app?app->selection_anchor:(terminal_selection_point){0};
	else *first=app->selection_anchor,*last=app->selection_focus;
}

static bool terminal_cell_selected(
	const terminal_app*app,uint64_t line,size_t column
){
	terminal_selection_point first,last,point={line,column};
	const gui_terminal_cell*cells;
	if(!terminal_selection_available(app))return false;
	terminal_selection_bounds(app,&first,&last);
	if(!terminal_selection_point_less(point,first)&&
		!terminal_selection_point_less(last,point))return true;
	if(!(cells=terminal_line_at(app,line)))return false;
	if(cells[column].continuation&&column){
		point.column--;
		return !terminal_selection_point_less(point,first)&&
			!terminal_selection_point_less(last,point);
	}
	if(column+1<app->screen.columns&&cells[column+1].continuation){
		point.column++;
		return !terminal_selection_point_less(point,first)&&
			!terminal_selection_point_less(last,point);
	}
	return false;
}

static terminal_selection_point terminal_point_at(
	const terminal_app*app,int64_t x,int64_t y
){
	int64_t column,row;
	column=(x-app->terminal_frame.x)/(int64_t)app->cell_width;
	row=(y-app->terminal_frame.y)/(int64_t)app->cell_height;
	if(x<app->terminal_frame.x)column=0;
	if(y<app->terminal_frame.y)row=0;
	if(column<0)column=0;
	else if((uint64_t)column>=app->screen.columns)column=(int64_t)app->screen.columns-1;
	if(row<0)row=0;
	else if((uint64_t)row>=app->screen.rows)row=(int64_t)app->screen.rows-1;
	return (terminal_selection_point){
		.line=app->history_sequence-app->view_offset+(uint64_t)row,
		.column=(size_t)column,
	};
}

int terminal_app_selection_begin(
	terminal_app*app,int64_t x,int64_t y,uint32_t slot,bool touch
){
	if(!app||!app->screen_cells){errno=EINVAL;return -1;}
	if(app->selecting&&
		(app->touch_selecting!=touch||(touch&&app->selection_slot!=slot)))return 0;
	app->selection_anchor=app->selection_focus=terminal_point_at(app,x,y);
	app->selection_slot=slot,app->touch_selecting=touch;
	app->selection_valid=app->selecting=true,app->dirty=true;
	return 0;
}

int terminal_app_selection_update(
	terminal_app*app,int64_t x,int64_t y,uint32_t slot,bool touch
){
	if(!app||!app->screen_cells){errno=EINVAL;return -1;}
	if(!app->selecting||app->touch_selecting!=touch||
		(touch&&app->selection_slot!=slot))return 0;
	app->selection_focus=terminal_point_at(app,x,y),app->dirty=true;
	return 0;
}

int terminal_app_selection_end(
	terminal_app*app,int64_t x,int64_t y,uint32_t slot,bool touch
){
	if(terminal_app_selection_update(app,x,y,slot,touch)<0)return -1;
	if(!app->selecting||app->touch_selecting!=touch||
		(touch&&app->selection_slot!=slot))return 0;
	app->selecting=false,app->touch_selecting=false;
	return terminal_app_copy_selection(app);
}

void terminal_app_selection_cancel(terminal_app*app){
	if(!app)return;
	if(app->selection_valid||app->selecting)app->dirty=true;
	app->selection_valid=false,app->selecting=false,app->touch_selecting=false;
}

int terminal_app_build_view(terminal_app*app,gui_terminal*view){
	uint64_t top=app->history_sequence-app->view_offset;
	for(size_t row=0;row<app->screen.rows;row++){
		uint64_t sequence=top+row;
		const gui_terminal_cell*source=terminal_line_at(app,sequence);
		if(!source){errno=ERANGE;return -1;}
		for(size_t column=0;column<app->screen.columns;column++){
			gui_terminal_cell cell=source[column];
			/*
			 * Selected text takes the accent, the way every other
			 * application marks a selection. Inverting it instead filled
			 * the cells with the foreground colour, which read as a grey
			 * slab of corruption rather than as selected text.
			 */
			if(terminal_cell_selected(app,sequence,column)){
				cell.foreground=app->theme.accent_text;
				cell.background=app->theme.accent;
				cell.foreground_indexed=false;
				cell.background_indexed=false;
				cell.attributes&=(uint16_t)~GUI_TERMINAL_INVERSE;
			}
			app->view_cells[row*app->screen.columns+column]=cell;
		}
	}
	*view=app->screen;
	view->cells=app->view_cells;
	view->cell_count=app->screen.columns*app->screen.rows;
	view->row_origin=0;
	view->cursor_visible=app->focused&&!app->view_offset&&!app->search_active;
	return 0;
}

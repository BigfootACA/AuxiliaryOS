/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>

static bool terminal_point_less(terminal_selection_point a,terminal_selection_point b){
	return a.line<b.line||(a.line==b.line&&a.column<b.column);
}

bool terminal_selection_available(const terminal_app*app){
	if(!app||!app->tsm||!app->selection_valid)return false;
	uint64_t first=app->history_sequence-app->history_count;
	uint64_t last=app->history_sequence+app->screen.rows;
	return app->selection_anchor.line>=first&&app->selection_anchor.line<last&&
		app->selection_focus.line>=first&&app->selection_focus.line<last&&
		app->selection_anchor.column<app->screen.columns&&app->selection_focus.column<app->screen.columns;
}

void terminal_selection_bounds(
	const terminal_app*app,terminal_selection_point*first,terminal_selection_point*last
){
	*first=app->selection_anchor,*last=app->selection_focus;
	if(terminal_point_less(*last,*first)){
		terminal_selection_point swap=*first;
		*first=*last,*last=swap;
	}
}

static terminal_selection_point terminal_point_at(terminal_app*app,int64_t x,int64_t y){
	int64_t column=(x-app->terminal_frame.x)/(int64_t)app->cell_width;
	int64_t row = (y - app->terminal_frame.y - app->scroll_pixels) /
		(int64_t)app->cell_height;
	if(column<0)column=0;
	if((uint64_t)column>=app->screen.columns)column=(int64_t)app->screen.columns-1;
	if(row<0)row=0;
	if((uint64_t)row>=app->screen.rows)row=(int64_t)app->screen.rows-1;
	uint64_t line=app->history_sequence-app->view_offset+(uint64_t)row;
	const gui_terminal_cell*cells=terminal_line_at(app,line);
	if(cells&&column&&cells[column].continuation)column--;
	return (terminal_selection_point){line,(size_t)column};
}

void terminal_app_selection_apply(terminal_app*app){
	terminal_selection_point points[2]={app->selection_anchor,app->selection_focus};
	size_t offset=app->view_offset;
	for(unsigned i=0;i<2;i++){
		size_t target=points[i].line<app->history_sequence?
			(size_t)(app->history_sequence-points[i].line):0;
		tsm_screen_sb_reset(app->tsm);
		tsm_screen_sb_up(app->tsm,(unsigned)target);
		unsigned y=(unsigned)(points[i].line-app->history_sequence+target);
		if(i)tsm_screen_selection_target(app->tsm,(unsigned)points[i].column,y);
		else tsm_screen_selection_start(app->tsm,(unsigned)points[i].column,y);
	}
	tsm_screen_sb_reset(app->tsm);
	tsm_screen_sb_up(app->tsm,(unsigned)offset);
	app->dirty=true;
}

int terminal_app_selection_begin(terminal_app*app,int64_t x,int64_t y,uint32_t slot,bool touch){
	if(!app||!app->tsm){errno=EINVAL;return -1;}
	app->selection_anchor=app->selection_focus=terminal_point_at(app,x,y);
	app->selection_slot=slot,app->touch_selecting=touch;
	app->selection_handles=touch;
	app->selection_valid=app->selecting=true;
	terminal_app_selection_apply(app);
	return 0;
}

int terminal_app_selection_update(terminal_app*app,int64_t x,int64_t y,uint32_t slot,bool touch){
	if(!app||!app->tsm){errno=EINVAL;return -1;}
	if(!app->selecting||app->touch_selecting!=touch||(touch&&app->selection_slot!=slot))return 0;
	if(app->handle_anchor)app->selection_anchor=terminal_point_at(app,x,y);
	else app->selection_focus=terminal_point_at(app,x,y);
	terminal_app_selection_apply(app);
	return 0;
}

int terminal_app_selection_end(terminal_app*app,int64_t x,int64_t y,uint32_t slot,bool touch){
	if(!app||!app->selecting||app->touch_selecting!=touch||(touch&&app->selection_slot!=slot))return 0;
	if(terminal_app_selection_update(app,x,y,slot,touch)<0)return -1;
	app->selecting=false,app->touch_selecting=false,app->handle_anchor=false;
	return terminal_app_copy_selection(app);
}

void terminal_app_selection_cancel(terminal_app*app){
	if(!app)return;
	if(app->selection_valid||app->selecting){
		tsm_screen_selection_reset(app->tsm);
		app->dirty=true;
	}
	app->selection_valid=false,app->selecting=false,app->touch_selecting=false,app->handle_anchor=false;
	app->selection_handles=false;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<libtsm-int.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

static gui_terminal_cell terminal_cell(
	terminal_app*app,const uint32_t*text,size_t length,unsigned width,
	const struct tsm_screen_attr*attr
){
	gui_terminal_cell cell={
		.code=length?text[0]:' ',.continuation=!width,
		.foreground=GUI_COLOR(attr->fr,attr->fg,attr->fb,255),
		.background=GUI_COLOR(attr->br,attr->bg,attr->bb,255),
		.attributes=(attr->bold?GUI_TERMINAL_BOLD:0)|
			(attr->italic?GUI_TERMINAL_ITALIC:0)|
			(attr->underline?GUI_TERMINAL_UNDERLINE:0)|
			(attr->inverse?GUI_TERMINAL_INVERSE:0)|
			(attr->blink?GUI_TERMINAL_BLINK:0),
	};
	if(attr->fccode==TSM_COLOR_FOREGROUND)cell.foreground=app->theme.foreground;
	if(attr->bccode==TSM_COLOR_BACKGROUND)cell.background=app->theme.background;
	for(size_t i=1;i<length&&i<=GUI_TERMINAL_MAX_COMBINING;i++)
		cell.combining[cell.combining_count++]=text[i];
	return cell;
}

void terminal_app_sync_screen(terminal_app*app){
	struct tsm_screen*tsm=app->tsm;
	unsigned flags=tsm_screen_get_flags(tsm);
	app->screen.cursor_column=tsm_screen_get_cursor_x(tsm);
	app->screen.cursor_row=tsm_screen_get_cursor_y(tsm);
	if(app->screen.cursor_column>=app->screen.columns)
		app->screen.cursor_column=app->screen.columns-1;
	if(app->screen.cursor_row>=app->screen.rows)
		app->screen.cursor_row=app->screen.rows-1;
	app->screen.cursor_visible=!(flags&TSM_SCREEN_HIDE_CURSOR);
	app->screen.alternate_active=(flags&TSM_SCREEN_ALTERNATE)!=0;
	app->screen.application_cursor_keys=tsm_vte_get_mode(app->vte,1);
	app->screen.application_keypad=tsm_vte_get_mode(app->vte,66);
	app->screen.bracketed_paste=tsm_vte_get_mode(app->vte,2004);
	app->screen.focus_reporting=tsm_vte_get_mode(app->vte,1004);
	app->screen.mouse_sgr=tsm_vte_get_mode(app->vte,1006);
	app->screen.mouse_mode=tsm_vte_get_mode(app->vte,1003)?GUI_TERMINAL_MOUSE_ANY:
		tsm_vte_get_mode(app->vte,1002)?GUI_TERMINAL_MOUSE_DRAG:
		tsm_vte_get_mode(app->vte,1000)?GUI_TERMINAL_MOUSE_BUTTON:
		tsm_vte_get_mode(app->vte,9)?GUI_TERMINAL_MOUSE_X10:GUI_TERMINAL_MOUSE_DISABLED;
	app->history_count=tsm->sb_count;
	app->history_sequence=tsm->sb_last_id;
	app->view_offset=tsm->sb_pos?(size_t)(tsm->sb_last_id-tsm->sb_pos->sb_id+1):0;
	app->line_cache=NULL,app->line_valid=false;
	if(app->selection_valid){
		struct selection_pos*positions[2]={&tsm->sel_start,&tsm->sel_end};
		terminal_selection_point*points[2]={&app->selection_anchor,&app->selection_focus};
		for(unsigned i=0;i<2;i++){
			if(!positions[i]->line&&positions[i]->y<0){
				terminal_app_selection_cancel(app);break;
			}
			points[i]->line=positions[i]->line?positions[i]->line->sb_id-1:
				app->history_sequence+(unsigned)positions[i]->y;
			points[i]->column=positions[i]->x;
		}
	}
}

/* libtsm's internal lines keep search and accessibility out of the renderer. */
const gui_terminal_cell*terminal_line_at(terminal_app*app,uint64_t sequence){
	struct tsm_screen*tsm=app->tsm;
	struct line*line;
	if(app->line_valid&&app->line_sequence==sequence)return app->line_cells;
	if(sequence<app->history_sequence-app->history_count)return NULL;
	if(sequence>=app->history_sequence){
		if(sequence-app->history_sequence>=app->screen.rows)return NULL;
		line=tsm->lines[sequence-app->history_sequence];
		app->line_cache=NULL;
	}else{
		line=app->line_cache;
		if(!line||sequence<app->line_sequence)line=tsm->sb_first;
		while(line&&line->sb_id<sequence+1)line=line->next;
		if(!line)return NULL;
		app->line_cache=line;
	}
	for(size_t x=0;x<app->screen.columns;x++){
		struct cell empty,*cell=&empty;
		size_t length;
		const uint32_t*text;
		if(x<line->size)cell=&line->cells[x];
		else screen_cell_init(tsm,&empty);
		text=tsm_symbol_get(tsm->sym_table,&cell->ch,&length);
		app->line_cells[x]=terminal_cell(app,text,cell->ch?length:0,cell->width,&cell->attr);
	}
	app->line_sequence=sequence,app->line_valid=true;
	return app->line_cells;
}

static void terminal_write(struct tsm_vte*vte,const char*text,size_t length,void*data){
	terminal_app*app=data;
	(void)vte;
	if(!app->write_error&&terminal_app_queue_input(app,text,length)<0)app->write_error=errno;
}

static void terminal_osc(struct tsm_vte*vte,const char*text,size_t length,void*data){
	terminal_app*app=data;
	size_t offset=0,used=0;
	(void)vte;
	if(length<2||(text[0]!='0'&&text[0]!='2')||text[1]!=';')return;
	for(offset=2;offset<length;){
		size_t count;
		uint32_t code;
		if(gui_utf8_decode(text+offset,length-offset,&count,&code)<0)return;
		if(code<32||code==127||used+count>=sizeof(app->title))break;
		memcpy(app->title+used,text+offset,count),used+=count,offset+=count;
	}
	app->title[used]=0,app->title_is_default=false;
	if(app->window_alive&&app->client&&(app->client->caps.features&WINDOW_FEATURE_TITLE))
		if(gui_window_client_set_title(app->client,app->title)<0)app->write_error=errno;
}

void terminal_app_apply_palette(terminal_app*app){
	if(!app)return;
	app->screen.default_foreground=app->theme.foreground;
	app->screen.default_background=app->theme.background;
	app->age = 0;
	app->dirty = true;
	app->content_mutated = true;
}

int terminal_app_resize_screen(terminal_app*app,size_t columns,size_t rows){
	gui_terminal_cell*view,*line;
	bool*damage;
	int r;
	if(!app||!columns||!rows||columns>TERMINAL_MAX_COLUMNS||rows>TERMINAL_MAX_ROWS){
		errno=EINVAL;return -1;
	}
	if(!app->tsm){
		if((r=tsm_screen_new(&app->tsm,NULL,NULL))<0){errno=-r;return -1;}
		tsm_screen_set_max_sb(app->tsm,(unsigned)app->history_capacity);
		if((r=tsm_vte_new(&app->vte,app->tsm,terminal_write,app,NULL,NULL))<0){
			tsm_screen_unref(app->tsm);
			app->tsm=NULL;
			errno=-r;return -1;
		}
		tsm_vte_set_osc_cb(app->vte,terminal_osc,app);
	}
	view=calloc(columns*rows,sizeof(*view));
	line=calloc(columns,sizeof(*line));
	damage=calloc(rows,sizeof(*damage));
	if(!view||!line||!damage){free(view),free(line),free(damage);return -1;}
	if((r=tsm_screen_resize(app->tsm,(unsigned)columns,(unsigned)rows))<0){
		free(view),free(line),free(damage);errno=-r;return -1;
	}
	free(app->view_cells),free(app->line_cells),free(app->damage);
	app->view_cells=view,app->line_cells=line,app->damage=damage;
	app->screen.cells=view,app->screen.columns=columns,app->screen.rows=rows;
	app->screen.primary_cells=view;
	app->screen.cell_count=app->screen.primary_cell_count=columns*rows;
	app->screen.scroll_top=0,app->screen.scroll_bottom=rows;
	terminal_app_selection_cancel(app);
	app->scroll_pixels = 0;
	app->scroll_frac = 0;
	terminal_app_sync_screen(app);
	terminal_app_apply_palette(app);
	return 0;
}

static int terminal_draw_cell(
	struct tsm_screen*tsm,uint64_t id,const uint32_t*text,size_t length,
	unsigned width,unsigned x,unsigned y,const struct tsm_screen_attr*attr,
	tsm_age_t age,void*data
){
	terminal_app*app=data;
	gui_terminal_cell cell;
	(void)tsm,(void)id;
	if(age&&app->age&&age<=app->age)return 0;
	cell=terminal_cell(app,text,length,width,attr);
	/* Remove libtsm's live cursor; the UI draws its own overlay. */
	if(app->screen.cursor_visible&&x==app->screen.cursor_column&&
		y>=app->view_offset&&y-app->view_offset==app->screen.cursor_row)
		cell.attributes^=GUI_TERMINAL_INVERSE;
	if(terminal_selection_available(app)){
		terminal_selection_point first,last;
		uint64_t line=app->history_sequence-app->view_offset+y;
		terminal_selection_bounds(app,&first,&last);
		if(line>=first.line&&line<=last.line&&
			(line!=first.line||x>=first.column)&&
			(line!=last.line||x<=last.column||(!width&&x==last.column+1))){
			cell.foreground=app->theme.accent_text,cell.background=app->theme.accent;
			cell.attributes&=~GUI_TERMINAL_INVERSE;
		}
	}
	if(memcmp(&cell,&app->view_cells[y*app->screen.columns+x],sizeof(cell))){
		app->view_cells[y*app->screen.columns+x]=cell;
		app->damage[y]=true;
	}
	return 0;
}

int terminal_app_build_view(terminal_app*app,gui_terminal*view){
	if(!app||!app->tsm){errno=EINVAL;return -1;}
	if(view->cursor_row<app->screen.rows)app->damage[view->cursor_row]=true;
	if(app->screen.cursor_row<app->screen.rows)app->damage[app->screen.cursor_row]=true;
	app->age=tsm_screen_draw(app->tsm,terminal_draw_cell,app);
	*view=app->screen;
	view->cells=app->view_cells,view->row_origin=0;
	return 0;
}

int terminal_app_feed_output(terminal_app*app,const void*data,size_t length){
	if(!app||!app->vte||(!data&&length)){errno=EINVAL;return -1;}
	app->write_error=0;
	tsm_vte_input(app->vte,data,length);
	terminal_app_sync_screen(app);
	if (app->screen.alternate_active || !app->history_count) {
		app->scroll_pixels = 0;
		app->scroll_frac = 0;
	}
	if(!terminal_selection_available(app))terminal_app_selection_cancel(app);
	if(terminal_app_search_refresh(app)<0)return -1;
	app->dirty = true;
	app->content_mutated = true;
	if(app->write_error){errno=app->write_error;return -1;}
	return 0;
}

int terminal_app_scroll(terminal_app*app,int64_t rows){
	if(!app||!app->tsm){errno=EINVAL;return -1;}
	if(rows>0)tsm_screen_sb_up(app->tsm,(unsigned)(rows>UINT_MAX?UINT_MAX:rows));
	else if(rows<0)tsm_screen_sb_down(app->tsm,(unsigned)(rows<-(int64_t)UINT_MAX?UINT_MAX:-rows));
	app->scroll_pixels = 0;
	app->scroll_frac = 0;
	terminal_app_sync_screen(app);
	app->dirty=true;
	return 0;
}

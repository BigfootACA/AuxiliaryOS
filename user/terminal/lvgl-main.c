/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<gui/bus.h>
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<gui/session.h>
#include<gui/shell-prefs.h>
#include<gui/style.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<getopt.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

#define TERMINAL_FONT_PX 14U
#define TERMINAL_PAD 12
#define TERMINAL_SEARCH_WIDTH 440
#define TERMINAL_SEARCH_HEIGHT 52
#define TERMINAL_SCROLLBAR_WIDTH 4
#define TERMINAL_SCROLLBAR_MIN 24
#define TERMINAL_RUN_BYTES 1024U
/* The longest the loop sleeps with nothing to read; LVGL's next timer cuts it short. */
#define TERMINAL_IDLE_WAIT_MS 500U
/* How often the saved theme and language are looked at. */
#define TERMINAL_PREFS_POLL_MS 1000U
#define TERMINAL_ICON_SEARCH "\xEF\x80\x82"

typedef struct terminal_ui terminal_ui;

struct terminal_ui{
	terminal_app app;
	aux_lv_window*window;
	lv_obj_t*screen;
	lv_obj_t*view;
	lv_obj_t*search;
	lv_obj_t*search_field;
	lv_obj_t*search_text;
	lv_obj_t*search_caret;
	lv_obj_t*search_status;
	lv_obj_t*search_buttons[3];
	const lv_font_t*font;
	/* The grid as it is drawn, built once per change rather than once per stripe. */
	gui_terminal view_cells;
	bool view_valid;
	int32_t pad;
	char run[TERMINAL_RUN_BYTES];
	char wm_socket[sizeof(WM_BUS_PREFIX)+16];
	shell_prefs_theme theme;
	int error;
	bool started;
	bool pointer_captured;
	bool ime_visible;
};

static terminal_ui terminal_ui_main;
static volatile int terminal_ui_stopping;

static void terminal_ui_signal(int signal_number){
	(void)signal_number;
	terminal_ui_stopping=1;
}

static lv_color_t terminal_lv(gui_color color){
	return lv_color_make(color.red,color.green,color.blue);
}

static gui_color terminal_gui(lv_color_t color){
	return GUI_COLOR(color.red,color.green,color.blue,255);
}

static void terminal_ui_fail(terminal_ui*ui){
	if(!ui->error)ui->error=errno?:EIO;
}

static size_t terminal_encode(uint32_t code,char text[5]){
	size_t length;
	if(code<0x80)text[0]=(char)code,length=1;
	else if(code<0x800){
		text[0]=(char)(0xc0|(code>>6)),text[1]=(char)(0x80|(code&0x3f));
		length=2;
	}else if(code<0x10000){
		text[0]=(char)(0xe0|(code>>12));
		text[1]=(char)(0x80|((code>>6)&0x3f)),text[2]=(char)(0x80|(code&0x3f));
		length=3;
	}else{
		text[0]=(char)(0xf0|(code>>18)),text[1]=(char)(0x80|((code>>12)&0x3f));
		text[2]=(char)(0x80|((code>>6)&0x3f)),text[3]=(char)(0x80|(code&0x3f));
		length=4;
	}
	text[length]=0;
	return length;
}

/*
 * The terminal's own colours follow the Material scheme: text on the lowest
 * surface, and a selection in the primary container like any other.
 */
static void terminal_ui_apply_scheme(terminal_ui*ui){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	ui->app.theme.background=terminal_gui(scheme->surface_container_lowest);
	ui->app.theme.foreground=terminal_gui(scheme->on_surface);
	ui->app.theme.accent=terminal_gui(scheme->primary_container);
	ui->app.theme.accent_text=terminal_gui(scheme->on_primary_container);
	terminal_app_apply_palette(&ui->app);
	ui->app.dirty=true;
}

/* Bold picks the bright half of the first eight colours, as terminals do; LVGL draws no bolder face. */
static void terminal_cell_colors(
	const gui_terminal*view,const gui_terminal_cell*cell,lv_color_t*foreground,lv_color_t*background
){
	gui_color fore,back,swap;
	if(cell->foreground_indexed){
		uint8_t index=cell->foreground_index;
		if((cell->attributes&GUI_TERMINAL_BOLD)&&index<8U)index=(uint8_t)(index+8U);
		fore=view->palette[index];
	}else fore=cell->foreground;
	back=cell->background_indexed?view->palette[cell->background_index]:cell->background;
	if(cell->attributes&GUI_TERMINAL_DIM)fore=gui_theme_blend(back,fore,128);
	if(((cell->attributes&GUI_TERMINAL_INVERSE)!=0)^view->reverse_video)swap=fore,fore=back,back=swap;
	*foreground=terminal_lv(fore),*background=terminal_lv(back);
}

static bool terminal_cell_plain(const gui_terminal_cell*cell){
	return !cell->continuation&&!cell->combining_count&&
		(!cell->code||(cell->code>=0x20&&cell->code<0x7f));
}

static void terminal_fill(
	lv_layer_t*layer,int32_t x1,int32_t y1,int32_t x2,int32_t y2,lv_color_t color,lv_opa_t opa,int32_t radius
){
	lv_draw_rect_dsc_t rect;
	lv_area_t area={x1,y1,x2,y2};
	if(x2<x1||y2<y1)return;
	lv_draw_rect_dsc_init(&rect);
	rect.bg_color=color;
	rect.bg_opa=opa;
	rect.radius=radius;
	lv_draw_rect(layer,&rect,&area);
}

static void terminal_text(
	terminal_ui*ui,lv_layer_t*layer,int32_t x,int32_t y,const char*text,size_t cells,lv_color_t color
){
	lv_draw_label_dsc_t label;
	lv_area_t area={x,y,x+(int32_t)(cells*ui->app.cell_width)-1,y+(int32_t)ui->app.cell_height-1};
	lv_draw_label_dsc_init(&label);
	label.font=ui->font;
	label.color=color;
	label.text=text;
	/* The run buffer is reused before the task draws. */
	label.text_local=1;
	label.flag=LV_TEXT_FLAG_EXPAND;
	lv_draw_label(layer,&label,&area);
}

enum terminal_line_segment{
	TERMINAL_LINE_LEFT=1U<<0,
	TERMINAL_LINE_RIGHT=1U<<1,
	TERMINAL_LINE_UP=1U<<2,
	TERMINAL_LINE_DOWN=1U<<3,
};

static unsigned terminal_line_segments(uint32_t code){
	switch(code){
	case 0x2500:return TERMINAL_LINE_LEFT|TERMINAL_LINE_RIGHT;
	case 0x2502:return TERMINAL_LINE_UP|TERMINAL_LINE_DOWN;
	case 0x250c:return TERMINAL_LINE_RIGHT|TERMINAL_LINE_DOWN;
	case 0x2510:return TERMINAL_LINE_LEFT|TERMINAL_LINE_DOWN;
	case 0x2514:return TERMINAL_LINE_RIGHT|TERMINAL_LINE_UP;
	case 0x2518:return TERMINAL_LINE_LEFT|TERMINAL_LINE_UP;
	case 0x251c:return TERMINAL_LINE_UP|TERMINAL_LINE_DOWN|TERMINAL_LINE_RIGHT;
	case 0x2524:return TERMINAL_LINE_UP|TERMINAL_LINE_DOWN|TERMINAL_LINE_LEFT;
	case 0x252c:return TERMINAL_LINE_LEFT|TERMINAL_LINE_RIGHT|TERMINAL_LINE_DOWN;
	case 0x2534:return TERMINAL_LINE_LEFT|TERMINAL_LINE_RIGHT|TERMINAL_LINE_UP;
	case 0x253c:return TERMINAL_LINE_LEFT|TERMINAL_LINE_RIGHT|TERMINAL_LINE_UP|TERMINAL_LINE_DOWN;
	default:return 0;
	}
}

/* Box lines meet edge to edge whatever the face has for them. */
static bool terminal_draw_line_cell(
	terminal_ui*ui,lv_layer_t*layer,int32_t x,int32_t y,uint32_t code,lv_color_t color
){
	unsigned segments=terminal_line_segments(code);
	int32_t width=(int32_t)ui->app.cell_width,height=(int32_t)ui->app.cell_height;
	int32_t stroke=aux_m3_dp(1)?:1,center_x=x+width/2,center_y=y+height/2;
	if(!segments)return false;
	if(segments&TERMINAL_LINE_LEFT)terminal_fill(layer,x,center_y,center_x,center_y+stroke-1,color,LV_OPA_COVER,0);
	if(segments&TERMINAL_LINE_RIGHT)
		terminal_fill(layer,center_x,center_y,x+width-1,center_y+stroke-1,color,LV_OPA_COVER,0);
	if(segments&TERMINAL_LINE_UP)terminal_fill(layer,center_x,y,center_x+stroke-1,center_y,color,LV_OPA_COVER,0);
	if(segments&TERMINAL_LINE_DOWN)
		terminal_fill(layer,center_x,center_y,center_x+stroke-1,y+height-1,color,LV_OPA_COVER,0);
	return true;
}

/*
 * One row: backgrounds in runs of one colour, plain text in runs of one
 * colour so the face lays it out once, and anything wider or stranger cell by
 * cell at its own column.
 */
static void terminal_draw_row(
	terminal_ui*ui,lv_layer_t*layer,const gui_terminal*view,size_t row,int32_t x0,int32_t y,lv_color_t base
){
	int32_t width=(int32_t)ui->app.cell_width,height=(int32_t)ui->app.cell_height;
	int32_t stroke=aux_m3_dp(1)?:1;
	size_t column=0;
	while(column<view->columns){
		lv_color_t foreground,background,next_foreground,next_background;
		size_t start=column;
		terminal_cell_colors(view,gui_terminal_cell_at(view,column,row),&foreground,&background);
		while(++column<view->columns){
			terminal_cell_colors(view,gui_terminal_cell_at(view,column,row),&next_foreground,&next_background);
			if(!lv_color_eq(next_background,background))break;
		}
		if(!lv_color_eq(background,base))terminal_fill(
			layer,x0+(int32_t)start*width,y,x0+(int32_t)column*width-1,y+height-1,background,LV_OPA_COVER,0
		);
	}
	column=0;
	while(column<view->columns){
		const gui_terminal_cell*cell=gui_terminal_cell_at(view,column,row);
		lv_color_t foreground,background;
		size_t start=column,used=0;
		terminal_cell_colors(view,cell,&foreground,&background);
		if(cell->continuation||(cell->attributes&GUI_TERMINAL_HIDDEN)){column++;continue;}
		if(terminal_cell_plain(cell)){
			while(column<view->columns&&used+1U<sizeof(ui->run)){
				const gui_terminal_cell*next=gui_terminal_cell_at(view,column,row);
				lv_color_t next_foreground,next_background;
				if(!terminal_cell_plain(next)||(next->attributes&GUI_TERMINAL_HIDDEN))break;
				terminal_cell_colors(view,next,&next_foreground,&next_background);
				if(!lv_color_eq(next_foreground,foreground))break;
				ui->run[used++]=next->code?(char)next->code:' ';
				column++;
			}
			while(used&&ui->run[used-1U]==' ')used--;
			if(used){
				ui->run[used]=0;
				terminal_text(ui,layer,x0+(int32_t)start*width,y,ui->run,used,foreground);
			}
			continue;
		}
		if(!terminal_draw_line_cell(ui,layer,x0+(int32_t)column*width,y,cell->code,foreground)){
			char text[5+4*GUI_TERMINAL_MAX_COMBINING];
			size_t length=terminal_encode(cell->code,text);
			for(size_t index=0;index<cell->combining_count;index++)
				length+=terminal_encode(cell->combining[index],text+length);
			terminal_text(ui,layer,x0+(int32_t)column*width,y,text,2,foreground);
		}
		column++;
	}
	for(column=0;column<view->columns;column++){
		const gui_terminal_cell*cell=gui_terminal_cell_at(view,column,row);
		lv_color_t foreground,background;
		int32_t x=x0+(int32_t)column*width;
		if(!(cell->attributes&(GUI_TERMINAL_UNDERLINE|GUI_TERMINAL_STRIKETHROUGH))||
			(cell->attributes&GUI_TERMINAL_HIDDEN))continue;
		terminal_cell_colors(view,cell,&foreground,&background);
		if(cell->attributes&GUI_TERMINAL_UNDERLINE)
			terminal_fill(layer,x,y+height-stroke-1,x+width-1,y+height-2,foreground,LV_OPA_COVER,0);
		if(cell->attributes&GUI_TERMINAL_STRIKETHROUGH)
			terminal_fill(layer,x,y+height/2,x+width-1,y+height/2+stroke-1,foreground,LV_OPA_COVER,0);
	}
}

/*
 * The cursor is a block in the primary colour while the window has focus and
 * the live screen shows, and an outline when the focus is elsewhere.
 */
static void terminal_draw_cursor(
	terminal_ui*ui,lv_layer_t*layer,const gui_terminal*view,int32_t x0,int32_t y0
){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	const terminal_app*app=&ui->app;
	const gui_terminal_cell*cell;
	int32_t x,y,width=(int32_t)app->cell_width,height=(int32_t)app->cell_height;
	if(view->cursor_column>=view->columns||view->cursor_row>=view->rows)return;
	if(app->view_offset||app->search_active||!app->screen.cursor_visible)return;
	cell=gui_terminal_cell_at(view,view->cursor_column,view->cursor_row);
	x=x0+(int32_t)view->cursor_column*width,y=y0+(int32_t)view->cursor_row*height;
	if(view->cursor_column+1U<view->columns&&
		gui_terminal_cell_at(view,view->cursor_column+1U,view->cursor_row)->continuation)width*=2;
	if(!app->focused){
		lv_draw_rect_dsc_t rect;
		lv_area_t area={x,y,x+width-1,y+height-1};
		lv_draw_rect_dsc_init(&rect);
		rect.bg_opa=LV_OPA_TRANSP;
		rect.border_color=scheme->primary;
		rect.border_width=aux_m3_dp(1)?:1;
		rect.border_opa=LV_OPA_COVER;
		lv_draw_rect(layer,&rect,&area);
		return;
	}
	terminal_fill(layer,x,y,x+width-1,y+height-1,scheme->primary,LV_OPA_COVER,0);
	if(!cell->continuation&&cell->code&&cell->code!=' '&&!(cell->attributes&GUI_TERMINAL_HIDDEN)){
		char text[5];
		(void)terminal_encode(cell->code,text);
		terminal_text(ui,layer,x,y,text,(size_t)(width/(int32_t)app->cell_width),scheme->on_primary);
	}
}

/* A thin thumb in the right padding while there is history to scroll back through. */
static void terminal_draw_scrollbar(terminal_ui*ui,lv_layer_t*layer,const lv_area_t*area){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	const terminal_app*app=&ui->app;
	uint64_t total=(uint64_t)app->history_count+app->screen.rows;
	int32_t track=(int32_t)(app->screen.rows*app->cell_height),thumb,top,x2;
	if(!app->history_count||!total||track<=0)return;
	thumb=(int32_t)((uint64_t)track*app->screen.rows/total);
	if(thumb<aux_m3_dp(TERMINAL_SCROLLBAR_MIN))thumb=aux_m3_dp(TERMINAL_SCROLLBAR_MIN);
	if(thumb>track)thumb=track;
	top=(int32_t)((uint64_t)(track-thumb)*(app->history_count-app->view_offset)/app->history_count);
	x2=area->x2-aux_m3_dp(4);
	terminal_fill(
		layer,x2-aux_m3_dp(TERMINAL_SCROLLBAR_WIDTH)+1,area->y1+ui->pad+top,x2,area->y1+ui->pad+top+thumb-1,
		scheme->on_surface_variant,app->view_offset?LV_OPA_60:LV_OPA_30,LV_RADIUS_CIRCLE
	);
}

static void terminal_view_draw(lv_event_t*event){
	terminal_ui*ui=lv_event_get_user_data(event);
	lv_layer_t*layer=lv_event_get_layer(event);
	const gui_terminal*view=&ui->view_cells;
	lv_area_t area;
	lv_color_t base;
	int32_t x0,y0,height=(int32_t)ui->app.cell_height;
	if(!ui->view_valid||!view->columns||!view->rows)return;
	lv_obj_get_coords(ui->view,&area);
	x0=area.x1+ui->pad,y0=area.y1+ui->pad;
	base=terminal_lv(view->reverse_video?view->default_foreground:view->default_background);
	terminal_fill(layer,area.x1,area.y1,area.x2,area.y2,base,LV_OPA_COVER,0);
	for(size_t row=0;row<view->rows;row++){
		int32_t y=y0+(int32_t)row*height;
		if(y+height<=layer->_clip_area.y1||y>layer->_clip_area.y2)continue;
		terminal_draw_row(ui,layer,view,row,x0,y,base);
	}
	terminal_draw_cursor(ui,layer,view,x0,y0);
	terminal_draw_scrollbar(ui,layer,&area);
}

/* The grid takes whatever the view leaves inside its padding. */
static void terminal_ui_regrid(terminal_ui*ui){
	terminal_app*app=&ui->app;
	lv_area_t area;
	int32_t width,height;
	size_t columns,rows;
	lv_obj_get_coords(ui->view,&area);
	width=lv_area_get_width(&area)-ui->pad*2,height=lv_area_get_height(&area)-ui->pad*2;
	if(width<(int32_t)app->cell_width)width=(int32_t)app->cell_width;
	if(height<(int32_t)app->cell_height)height=(int32_t)app->cell_height;
	app->terminal_frame=(gui_rect){area.x1+ui->pad,area.y1+ui->pad,(uint32_t)width,(uint32_t)height};
	app->surface=(gui_rect){0,0,(uint32_t)lv_obj_get_width(ui->screen),(uint32_t)lv_obj_get_height(ui->screen)};
	if(!ui->started)return;
	columns=(size_t)width/app->cell_width,rows=(size_t)height/app->cell_height;
	if(columns>TERMINAL_MAX_COLUMNS)columns=TERMINAL_MAX_COLUMNS;
	if(rows>TERMINAL_MAX_ROWS)rows=TERMINAL_MAX_ROWS;
	if(columns==app->screen.columns&&rows==app->screen.rows)return;
	if(terminal_app_resize_screen(app,columns,rows)<0||terminal_app_resize_pty(app)<0){
		terminal_ui_fail(ui);
		ui->view_valid=false;
		return;
	}
	/* The cells drawn from were reallocated; take them again before anything draws. */
	ui->view_valid=terminal_app_build_view(app,&ui->view_cells)==0;
	app->dirty=true;
}

static void terminal_view_resized(lv_event_t*event){
	terminal_ui_regrid(lv_event_get_user_data(event));
}

static void terminal_search_previous(lv_event_t*event){
	terminal_ui*ui=lv_event_get_user_data(event);
	if(ui->app.search_active&&terminal_app_search_next(&ui->app,true)<0)terminal_ui_fail(ui);
}

static void terminal_search_next(lv_event_t*event){
	terminal_ui*ui=lv_event_get_user_data(event);
	if(ui->app.search_active&&terminal_app_search_next(&ui->app,false)<0)terminal_ui_fail(ui);
}

static void terminal_search_close(lv_event_t*event){
	terminal_ui*ui=lv_event_get_user_data(event);
	terminal_app_search_close(&ui->app);
}

static void terminal_ui_style(terminal_ui*ui){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_set_style_bg_color(ui->screen,scheme->surface_container_lowest,0);
	lv_obj_set_style_bg_color(ui->view,scheme->surface_container_lowest,0);
	lv_obj_set_style_bg_color(ui->search,scheme->surface_container_high,0);
	lv_obj_set_style_text_color(ui->search,scheme->on_surface_variant,0);
	lv_obj_set_style_bg_color(ui->search_caret,scheme->primary,0);
	lv_obj_set_style_text_color(ui->search_status,scheme->error,0);
}

/*
 * Find floats over the top right of the output as a Material search bar, so
 * opening it never shrinks the grid and sends the program a new size. Typing
 * reaches it through the terminal's keys; the buttons are LVGL's.
 */
static void terminal_build_search(terminal_ui*ui){
	static const char*const icons[3]={LV_SYMBOL_UP,LV_SYMBOL_DOWN,LV_SYMBOL_CLOSE};
	static const lv_event_cb_t actions[3]={terminal_search_previous,terminal_search_next,terminal_search_close};
	lv_obj_t*icon;
	ui->search=lv_obj_create(ui->screen);
	lv_obj_set_size(ui->search,aux_m3_dp(TERMINAL_SEARCH_WIDTH),aux_m3_dp(TERMINAL_SEARCH_HEIGHT));
	lv_obj_set_style_max_width(ui->search,LV_PCT(92),0);
	lv_obj_align(ui->search,LV_ALIGN_TOP_RIGHT,-aux_m3_dp(16),aux_m3_dp(12));
	lv_obj_set_style_bg_opa(ui->search,LV_OPA_COVER,0);
	lv_obj_set_style_radius(ui->search,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_border_width(ui->search,0,0);
	lv_obj_set_style_shadow_width(ui->search,aux_m3_dp(16),0);
	lv_obj_set_style_shadow_offset_y(ui->search,aux_m3_dp(4),0);
	lv_obj_set_style_shadow_color(ui->search,lv_color_black(),0);
	lv_obj_set_style_shadow_opa(ui->search,LV_OPA_30,0);
	lv_obj_set_style_pad_left(ui->search,aux_m3_dp(16),0);
	lv_obj_set_style_pad_right(ui->search,aux_m3_dp(4),0);
	lv_obj_set_style_pad_ver(ui->search,0,0);
	lv_obj_set_style_pad_column(ui->search,aux_m3_dp(4),0);
	lv_obj_set_flex_flow(ui->search,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(ui->search,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(ui->search,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(ui->search,LV_OBJ_FLAG_HIDDEN);
	icon=lv_label_create(ui->search);
	lv_label_set_text(icon,TERMINAL_ICON_SEARCH);
	lv_obj_set_style_pad_right(icon,aux_m3_dp(8),0);
	ui->search_field=lv_obj_create(ui->search);
	lv_obj_set_height(ui->search_field,LV_PCT(100));
	lv_obj_set_flex_grow(ui->search_field,1);
	lv_obj_set_style_bg_opa(ui->search_field,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(ui->search_field,0,0);
	lv_obj_set_style_pad_all(ui->search_field,0,0);
	lv_obj_set_style_pad_column(ui->search_field,aux_m3_dp(1),0);
	lv_obj_set_flex_flow(ui->search_field,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(ui->search_field,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollbar_mode(ui->search_field,LV_SCROLLBAR_MODE_OFF);
	lv_obj_remove_flag(ui->search_field,LV_OBJ_FLAG_CLICKABLE);
	ui->search_text=aux_m3_text(ui->search_field,AUX_M3_TEXT_BODY,"");
	ui->search_caret=lv_obj_create(ui->search_field);
	lv_obj_set_size(ui->search_caret,aux_m3_dp(2),aux_m3_dp(20));
	lv_obj_set_style_bg_opa(ui->search_caret,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(ui->search_caret,0,0);
	lv_obj_set_style_radius(ui->search_caret,0,0);
	lv_obj_remove_flag(ui->search_caret,LV_OBJ_FLAG_CLICKABLE);
	ui->search_status=aux_m3_text(ui->search,AUX_M3_TEXT_LABEL,"");
	for(unsigned index=0;index<3U;index++){
		ui->search_buttons[index]=aux_m3_button(ui->search,AUX_M3_BUTTON_ICON,icons[index],NULL);
		lv_group_remove_obj(ui->search_buttons[index]);
		lv_obj_add_event_cb(ui->search_buttons[index],actions[index],LV_EVENT_CLICKED,ui);
	}
}

static void terminal_build(terminal_ui*ui){
	ui->screen=(lv_obj_t*)aux_lv_window_screen(ui->window);
	lv_obj_remove_flag(ui->screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_pad_all(ui->screen,0,0);
	lv_obj_set_style_bg_opa(ui->screen,LV_OPA_COVER,0);
	ui->view=lv_obj_create(ui->screen);
	lv_obj_set_size(ui->view,LV_PCT(100),LV_PCT(100));
	lv_obj_set_style_bg_opa(ui->view,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(ui->view,0,0);
	lv_obj_set_style_radius(ui->view,0,0);
	lv_obj_set_style_pad_all(ui->view,0,0);
	lv_obj_remove_flag(ui->view,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(ui->view,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(ui->view,terminal_view_draw,LV_EVENT_DRAW_MAIN,ui);
	lv_obj_add_event_cb(ui->view,terminal_view_resized,LV_EVENT_SIZE_CHANGED,ui);
	terminal_build_search(ui);
	terminal_ui_style(ui);
}

static bool terminal_point_in(lv_obj_t*obj,int64_t x,int64_t y){
	lv_area_t area;
	if(!obj||lv_obj_has_flag(obj,LV_OBJ_FLAG_HIDDEN))return false;
	lv_obj_get_coords(obj,&area);
	return x>=area.x1&&x<=area.x2&&y>=area.y1&&y<=area.y2;
}

/* The search bar is LVGL's to answer; everything else on the grid is the terminal's. */
static void terminal_ui_pointer(terminal_ui*ui,const struct window_event*event){
	const struct window_event_input*input=&event->input;
	bool inside=terminal_point_in(ui->view,input->local_x,input->local_y)&&
		!terminal_point_in(ui->search,input->local_x,input->local_y);
	bool touch=event->type>=WINDOW_EVENT_TOUCH_DOWN&&event->type<=WINDOW_EVENT_TOUCH_CANCEL;
	int result;
	bool press=event->type==WINDOW_EVENT_TOUCH_DOWN||
		(event->type==WINDOW_EVENT_POINTER_BUTTON&&input->input_value);
	switch(event->type){
	case WINDOW_EVENT_POINTER_ENTER:return;
	/* A press on the grid keeps the pointer until it lifts, wherever it goes meanwhile. */
	case WINDOW_EVENT_POINTER_BUTTON:case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_UP:
		if(press){
			if(!inside)return;
			ui->pointer_captured=true;
		}else{
			if(!ui->pointer_captured)return;
			ui->pointer_captured=false;
		}
		break;
	case WINDOW_EVENT_POINTER_MOTION:case WINDOW_EVENT_TOUCH_MOTION:
		if(!inside&&!ui->pointer_captured)return;
		break;
	case WINDOW_EVENT_POINTER_AXIS:
		if(!inside)return;
		break;
	default:
		ui->pointer_captured=false;
		break;
	}
	result=touch?terminal_app_touch_event(&ui->app,event):terminal_app_pointer_event(&ui->app,event);
	if(result<0)terminal_ui_fail(ui);
}

/*
 * Keys reach the terminal untranslated, as the canvas front end took them;
 * LVGL has no keypad here. Pointer input is shared with the search bar.
 */
static void terminal_ui_observe(void*opaque,aux_lv_window*window,const struct window_event*event){
	terminal_ui*ui=opaque;
	terminal_app*app=&ui->app;
	int result=0;
	(void)window;
	if(!ui->started||ui->error)return;
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		terminal_app_selection_cancel(app);
		app->pointer_buttons=0;
		ui->pointer_captured=false;
	}
	switch(event->type){
	case WINDOW_EVENT_ACCESSIBILITY_ACTION:
		result=terminal_accessibility_handle_event(app,event);
		break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		app->focused=true,app->dirty=true;
		if(app->screen.focus_reporting)result=terminal_app_queue_input(app,"\033[I",3);
		break;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		app->focused=false,app->dirty=true;
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		if(app->screen.focus_reporting)result=terminal_app_queue_input(app,"\033[O",3);
		break;
	case WINDOW_EVENT_KEYBOARD_RESET:
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		break;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(app->focused&&event->input.input_type==EV_KEY)
			result=terminal_app_key(app,event->input.input_code,event->input.input_value);
		break;
	case WINDOW_EVENT_POINTER_ENTER:case WINDOW_EVENT_POINTER_LEAVE:case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:case WINDOW_EVENT_POINTER_AXIS:case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_MOTION:case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		terminal_ui_pointer(ui,event);
		break;
	default:break;
	}
	/* An action on a node that has gone is the reader's mistake, not the terminal's. */
	if(result<0&&event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)terminal_ui_fail(ui);
}

static void terminal_ui_search_layout(terminal_ui*ui){
	terminal_search_layout*layout=&ui->app.search_layout;
	lv_obj_t*objects[5]={ui->search,ui->search_field,ui->search_buttons[0],ui->search_buttons[1],ui->search_buttons[2]};
	gui_rect*rects[5]={&layout->bar,&layout->field,&layout->previous,&layout->next,&layout->close};
	for(unsigned index=0;index<5U;index++){
		lv_area_t area;
		lv_obj_get_coords(objects[index],&area);
		*rects[index]=(gui_rect){
			area.x1,area.y1,(uint32_t)lv_area_get_width(&area),(uint32_t)lv_area_get_height(&area)
		};
	}
}

/* Bring the widgets in line with the terminal after anything changed it. */
static void terminal_ui_sync(terminal_ui*ui){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	terminal_app*app=&ui->app;
	if(!app->dirty)return;
	app->dirty=false;
	ui->view_valid=terminal_app_build_view(app,&ui->view_cells)==0;
	(void)gui_terminal_take_damage(&app->screen,NULL,NULL);
	lv_obj_invalidate(ui->view);
	if(app->search_active){
		bool empty=!app->search_length;
		lv_obj_remove_flag(ui->search,LV_OBJ_FLAG_HIDDEN);
		lv_label_set_text(ui->search_text,empty?gui_i18n_tr("Search scrollback"):app->search_query);
		lv_obj_set_style_text_color(ui->search_text,empty?scheme->on_surface_variant:scheme->on_surface,0);
		lv_obj_move_to_index(ui->search_caret,empty?0:-1);
		lv_label_set_text(ui->search_status,app->search_not_found?gui_i18n_tr("No matches"):"");
		lv_obj_update_layout(ui->screen);
		lv_obj_scroll_to_x(ui->search_field,LV_COORD_MAX,LV_ANIM_OFF);
		terminal_ui_search_layout(ui);
	}else{
		lv_obj_add_flag(ui->search,LV_OBJ_FLAG_HIDDEN);
		app->search_layout=(terminal_search_layout){0};
	}
	if(terminal_accessibility_publish(app)<0)terminal_ui_fail(ui);
}

static void terminal_ui_sync_ime(terminal_ui*ui){
	bool requested=terminal_app_wants_ime(&ui->app);
	if(requested==ui->ime_visible)return;
	if(requested)(void)gui_wm_client_ime_show(ui->wm_socket,aux_lv_window_id(ui->window));
	else (void)gui_wm_client_ime_hide(ui->wm_socket);
	ui->ime_visible=requested;
}

static void terminal_ui_apply_theme(terminal_ui*ui,shell_prefs_theme kind){
	lv_display_t*display=lv_obj_get_display(ui->screen);
	if(!aux_m3_theme_init(display,kind))return;
	aux_lv_fonts_apply(display);
	ui->theme=kind;
	if(ui->view){
		terminal_ui_style(ui);
		terminal_ui_apply_scheme(ui);
	}
}

/* The saved theme and language, looked at when the session says they changed. */
static void terminal_prefs_check(terminal_ui*ui){
	shell_prefs prefs;
	shell_prefs_init(&prefs);
	if(shell_prefs_load(&prefs,NULL)==0&&prefs.theme!=ui->theme)
		terminal_ui_apply_theme(ui,prefs.theme);
	if(gui_i18n_sync_prefs(NULL)){
		if(ui->app.title_is_default){
			strlcpy(ui->app.title,gui_i18n_tr("Terminal"),sizeof(ui->app.title));
			(void)gui_window_client_set_title(ui->app.client,ui->app.title);
		}
		ui->app.dirty=true;
	}
}

static void terminal_prefs_saved(int bus,int watch,const ipcbus_message*message,void*userdata){
	(void)bus,(void)watch;
	if(message->type==IPCBUS_MSG_CHANGED)terminal_prefs_check(userdata);
}

/* Outside a session nobody says so, and the file is looked at now and then instead. */
static void terminal_prefs_tick(lv_timer_t*timer){
	terminal_prefs_check(lv_timer_get_user_data(timer));
}

static void terminal_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [--] [COMMAND [ARG]...]\n"
		"Run a command in a graphical pseudo-terminal window.\n\n"
		"  -d, --display=INDEX       use output INDEX (default: 0)\n"
		"  -g, --geometry=COLSxROWS initial terminal geometry (default: 100x32)\n"
		"  -s, --scrollback=LINES   retained history rows (default: 1024)\n"
		"  -h, --help               display this help and exit\n\n"
		"With no COMMAND, run /bin/sh. Shift+PageUp and Shift+PageDown scroll;\n"
		"Ctrl+Shift+C and Ctrl+Shift+V copy and paste the current selection;\n"
		"Ctrl+Shift+F searches retained terminal output.\n",
		name
	);
}

static int terminal_parse_unsigned(
	const char*text,unsigned long maximum,unsigned long*value
){
	char*end;
	unsigned long parsed;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;
	parsed=strtoul(text,&end,10);
	if(errno||*end||parsed>maximum){errno=ERANGE;return -1;}
	*value=parsed;
	return 0;
}

static int terminal_parse_geometry(
	const char*text,size_t*columns,size_t*rows
){
	char*end;
	unsigned long width,height;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;
	width=strtoul(text,&end,10);
	if(errno||end==text||(*end!='x'&&*end!='X')||!end[1]){errno=EINVAL;return -1;}
	text=end+1;
	errno=0;
	height=strtoul(text,&end,10);
	if(errno||*end||!width||!height||width>TERMINAL_MAX_COLUMNS||height>TERMINAL_MAX_ROWS){
		errno=ERANGE;
		return -1;
	}
	*columns=(size_t)width,*rows=(size_t)height;
	return 0;
}

static int terminal_parse_options(
	int argc,char**argv,terminal_config*config
){
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"geometry",required_argument,NULL,'g'},
		{"scrollback",required_argument,NULL,'s'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	while((option=getopt_long(argc,argv,"d:g:s:h",options,NULL))!=-1){
		unsigned long value;
		switch(option){
		case 'd':
			if(terminal_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&value)<0)return -1;
			config->output=(unsigned)value;
			break;
		case 'g':
			if(terminal_parse_geometry(optarg,&config->columns,&config->rows)<0)return -1;
			break;
		case 's':
			if(terminal_parse_unsigned(optarg,TERMINAL_MAX_SCROLLBACK,&value)<0)return -1;
			config->scrollback_rows=(size_t)value;
			break;
		case 'h':terminal_usage(argv[0]);return 1;
		default:return -1;
		}
	}
	return 0;
}

/*
 * A window sized for the requested grid at the face's cell size, within the
 * output and centred on it.
 */
static int terminal_ui_open(terminal_ui*ui,const shell_prefs*prefs){
	gui_window_caps caps;
	struct aux_lv_window_create create;
	uint32_t dpi=aux_lv_app_output_dpi(ui->app.output,prefs->dpi,&caps),output_dpi=0;
	uint64_t width,height;
	if(gui_window_output_dpi(ui->app.output,&output_dpi)<0)output_dpi=0;
	gui_style_set_output_dpi(output_dpi);
	shell_prefs_set_ui_dpi(dpi);
	if(aux_lv_init()<0||aux_lv_fonts_init()<0)return -1;
	ui->font=aux_lv_font_mono_px(TERMINAL_FONT_PX);
	ui->app.cell_width=(uint32_t)lv_font_get_glyph_width(ui->font,'M',0)?:1U;
	ui->app.cell_height=(uint32_t)lv_font_get_line_height(ui->font)?:1U;
	ui->pad=(int32_t)shell_prefs_px(TERMINAL_PAD);
	width=ui->app.requested_columns*ui->app.cell_width+(uint64_t)ui->pad*2U;
	height=ui->app.requested_rows*ui->app.cell_height+(uint64_t)ui->pad*2U;
	if(caps.width&&width>caps.width)width=caps.width;
	if(caps.height&&height>caps.height)height=caps.height;
	create=(struct aux_lv_window_create){
		.output=ui->app.output,
		.x=caps.width?(int64_t)(caps.width-width)/2:0,
		.y=caps.height?(int64_t)(caps.height-height)/2:0,
		.width=(uint32_t)width,
		.height=(uint32_t)height,
		.dpi=dpi,
		.title=ui->app.title,
		.decorated=true,
		.disable_keypad=true,
		.disable_cursor=true,
		.partial_flush=true,
		.start_hidden=true,
		.own_accessibility=true,
		.event_observer=terminal_ui_observe,
		.event_opaque=ui,
	};
	if(!(ui->window=aux_lv_window_create(&create)))return -1;
	ui->app.client=aux_lv_window_client(ui->window);
	ui->app.window_alive=true;
	aux_lv_window_set_refresh(ui->window,false);
	ui->screen=(lv_obj_t*)aux_lv_window_screen(ui->window);
	terminal_ui_apply_theme(ui,prefs->theme);
	lv_theme_apply(ui->screen);
	terminal_build(ui);
	lv_obj_update_layout(ui->screen);
	terminal_ui_regrid(ui);
	terminal_ui_apply_scheme(ui);
	return 0;
}

static int terminal_ui_start(terminal_ui*ui){
	size_t columns=ui->app.terminal_frame.width/ui->app.cell_width;
	size_t rows=ui->app.terminal_frame.height/ui->app.cell_height;
	if(terminal_app_start(&ui->app,columns?:1U,rows?:1U)<0)return -1;
	ui->started=true;
	terminal_ui_sync(ui);
	lv_obj_invalidate(ui->screen);
	lv_refr_now(lv_obj_get_display(ui->screen));
	if(aux_lv_window_present_full(ui->window)<0)return -1;
	if(gui_window_client_set_visible(ui->app.client,true,1)<0)return -1;
	aux_lv_window_set_refresh(ui->window,true);
	return 0;
}

/*
 * One loop for both descriptors: the program's output and the window's events
 * wake it, LVGL's next timer bounds the sleep, and the grid is brought up to
 * date before LVGL draws.
 */
static uint64_t terminal_now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static int terminal_ui_run(terminal_ui*ui){
	int prefs_watch=gui_session_watch_prefs(terminal_prefs_saved,ui);
	lv_timer_t*prefs_timer=prefs_watch<0?lv_timer_create(terminal_prefs_tick,TERMINAL_PREFS_POLL_MS,ui):NULL;
	uint64_t ticked=terminal_now_ms();
	bool again=false;
	int saved=0;
	while(!terminal_ui_stopping&&ui->app.running&&aux_lv_window_alive(ui->window)&&!ui->error){
		struct pollfd fds[2];
		short pty_events=POLLIN;
		uint32_t next=lv_timer_get_time_until_next();
		uint64_t now;
		int ready;
		if(ui->app.input_offset<ui->app.input_length)pty_events|=POLLOUT;
		fds[0]=(struct pollfd){.fd=ui->app.pty_fd,.events=pty_events};
		/*
		 * The bus brings the window's events with everything else, and what
		 * came there is dispatched here: the window's poll below does not
		 * wait. Events dispatched already wait in its queue, not on the bus.
		 */
		fds[1]=(struct pollfd){.fd=gui_bus_current(),.events=POLLIN};
		if(gui_window_client_has_events(aux_lv_window_client(ui->window)))again=true;
		ready=poll(fds,2,again?0:(int)(next<TERMINAL_IDLE_WAIT_MS?next:TERMINAL_IDLE_WAIT_MS));
		if(ready<0){
			if(errno==EINTR)continue;
			saved=errno;
			break;
		}
		if(fds[1].fd>=0&&fds[1].revents)(void)gui_bus_dispatch();
		if(ready>0&&terminal_app_service_pty(&ui->app,fds[0].revents)<0){saved=errno;break;}
		terminal_ui_sync(ui);
		/* A poll without a timeout counts no time for LVGL; the wait above is the loop's to add. */
		now=terminal_now_ms();
		if(now>ticked)aux_lv_tick((uint32_t)(now-ticked>TERMINAL_IDLE_WAIT_MS?TERMINAL_IDLE_WAIT_MS:now-ticked));
		ticked=now;
		if(aux_lv_window_poll(ui->window,0)<0){
			/* Closing the window from its frame answers ENODEV until the destroyed event is read. */
			saved=errno==ENODEV?0:errno;
			break;
		}
		/* Input LVGL just delivered may have changed the grid; draw that before sleeping. */
		again=ui->app.dirty;
		terminal_ui_sync_ime(ui);
	}
	if(prefs_timer)lv_timer_delete(prefs_timer);
	if(prefs_watch>=0)(void)ipcbus_close(prefs_watch);
	if(!saved&&ui->error)saved=ui->error;
	if(saved){errno=saved;return -1;}
	return 0;
}

int main(int argc,char**argv){
	static char*default_arguments[]={"/bin/sh",NULL};
	terminal_config config={
		.backend=&terminal_posix_backend,
		.command="/bin/sh",
		.arguments=default_arguments,
		.columns=TERMINAL_DEFAULT_COLUMNS,
		.rows=TERMINAL_DEFAULT_ROWS,
		.scrollback_rows=TERMINAL_DEFAULT_SCROLLBACK,
	};
	terminal_ui*ui=&terminal_ui_main;
	shell_prefs prefs;
	int result,status=1,saved=0;
	result=terminal_parse_options(argc,argv,&config);
	if(result>0)return 0;
	if(result<0){terminal_usage(argv[0]);return 2;}
	if(optind<argc)config.command=argv[optind],config.arguments=argv+optind;
	if(gui_wm_client_path(config.output,ui->wm_socket,sizeof(ui->wm_socket))<0){
		fprintf(stderr,"terminal: %s\n",strerror(errno));
		return 1;
	}
	if(signal(SIGINT,terminal_ui_signal)==SIG_ERR||signal(SIGTERM,terminal_ui_signal)==SIG_ERR){
		fprintf(stderr,"terminal: signal: %s\n",strerror(errno));
		return 1;
	}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(terminal_app_init_model(&ui->app,&config)<0){
		fprintf(stderr,"terminal: %s\n",strerror(errno));
		return 1;
	}
	if(terminal_ui_open(ui,&prefs)<0||terminal_ui_start(ui)<0)saved=errno?:EIO;
	else if(terminal_ui_run(ui)<0)saved=errno;
	status=saved?1:terminal_app_exit_status(&ui->app);
	if(ui->ime_visible)(void)gui_wm_client_ime_hide(ui->wm_socket);
	if(terminal_app_destroy(&ui->app)<0&&!saved)saved=errno,status=1;
	if(ui->window)aux_lv_window_destroy(ui->window);
	if(saved)fprintf(stderr,"terminal: %s\n",strerror(saved));
	return status;
}

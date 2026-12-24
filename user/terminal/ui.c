/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ui.h"
#include<gui/bus.h>
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/session.h>
#include<gui/theme-pack.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

#define TERMINAL_FONT_PX 14U
#define TERMINAL_PAD 12
#define TERMINAL_BAR_HEIGHT_DP 64U
#define TERMINAL_SEARCH_WIDTH 440
#define TERMINAL_SEARCH_HEIGHT 52
#define TERMINAL_SCROLLBAR_WIDTH 4
#define TERMINAL_SCROLLBAR_MIN 24
#define TERMINAL_READER_BYTES 4096U
/* The longest the loop sleeps with nothing to read; LVGL's next timer cuts it short. */
#define TERMINAL_IDLE_WAIT_MS 500U
/* How often the saved theme and language are looked at. */
#define TERMINAL_PREFS_POLL_MS 1000U
#define TERMINAL_ICON_SEARCH "\xEF\x80\x82"

volatile sig_atomic_t terminal_ui_stopping;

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
	ui->drawn_valid = false;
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

static lv_color_t terminal_cell_bg_color(const gui_terminal *view,
					 const gui_terminal_cell *cell)
{
	if (((cell->attributes & GUI_TERMINAL_INVERSE) != 0) ^ view->reverse_video) {
		lv_color_t fg, bg;

		terminal_cell_colors(view, cell, &fg, &bg);
		return bg;
	}
	return terminal_lv(cell->background_indexed ?
			   view->palette[cell->background_index] : cell->background);
}

static lv_color_t terminal_cell_fg_color(const gui_terminal *view,
					 const gui_terminal_cell *cell)
{
	if (!(cell->attributes & (GUI_TERMINAL_DIM | GUI_TERMINAL_INVERSE)) &&
	    !view->reverse_video) {
		if (cell->foreground_indexed) {
			uint8_t index = cell->foreground_index;

			if ((cell->attributes & GUI_TERMINAL_BOLD) && index < 8U)
				index = (uint8_t)(index + 8U);
			return terminal_lv(view->palette[index]);
		}
		return terminal_lv(cell->foreground);
	}
	{
		lv_color_t fg, bg;

		terminal_cell_colors(view, cell, &fg, &bg);
		return fg;
	}
}

static bool terminal_cell_plain(const gui_terminal_cell*cell){
	return !cell->continuation&&!cell->combining_count&&
		(!cell->code||(cell->code>=0x20&&cell->code<0x7f));
}

static void terminal_ui_refr_ready(lv_event_t *event)
{
	terminal_ui *ui = lv_event_get_user_data(event);

	if (ui)
		ui->text_arena_used = 0;
}

static void terminal_ui_ensure_text_arena(terminal_ui *ui, size_t rows, size_t cols)
{
	size_t need;
	char *buf;

	if (!ui || ui->text_arena_used)
		return;
	need = (rows + 2U) * (cols * 2U + 16U);
	if (need < 16384U)
		need = 16384U;
	if (need > 262144U)
		need = 262144U;
	if (ui->text_arena && ui->text_arena_cap >= need)
		return;
	buf = realloc(ui->text_arena, need);
	if (!buf)
		return;
	ui->text_arena = buf;
	ui->text_arena_cap = need;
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
	terminal_ui *ui, lv_layer_t *layer, int32_t x, int32_t y,
	const char *text, size_t cells, lv_color_t color
)
{
	lv_draw_label_dsc_t label;
	lv_area_t area = {
		x, y,
		x + (int32_t)(cells * ui->app.cell_width) - 1,
		y + (int32_t)ui->app.cell_height - 1
	};
	size_t len = strlen(text);

	lv_draw_label_dsc_init(&label);
	label.font = ui->font;
	label.color = color;
	if (ui->text_arena && ui->text_arena_used + len + 1U <= ui->text_arena_cap) {
		char *dst = ui->text_arena + ui->text_arena_used;

		memcpy(dst, text, len + 1U);
		ui->text_arena_used += len + 1U;
		label.text = dst;
		label.text_local = 0;
	} else {
		label.text = text;
		label.text_local = 1;
	}
	label.flag = LV_TEXT_FLAG_EXPAND;
	lv_draw_label(layer, &label, &area);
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
static void terminal_draw_cells(terminal_ui *ui, lv_layer_t *layer,
				const gui_terminal *view,
				const gui_terminal_cell *cells,
				int32_t x0, int32_t y, lv_color_t base)
{
	int32_t width = (int32_t)ui->app.cell_width;
	int32_t height = (int32_t)ui->app.cell_height;
	int32_t stroke = aux_m3_dp(1) ?: 1;
	size_t column = 0;
	bool has_decor = false;

	while (column < view->columns) {
		lv_color_t background, next_background;
		size_t start = column;

		background = terminal_cell_bg_color(view, &cells[column]);
		while (++column < view->columns) {
			next_background = terminal_cell_bg_color(view, &cells[column]);
			if (!lv_color_eq(next_background, background))
				break;
		}
		if (!lv_color_eq(background, base))
			terminal_fill(layer, x0 + (int32_t)start * width, y,
				      x0 + (int32_t)column * width - 1, y + height - 1,
				      background, LV_OPA_COVER, 0);
	}
	column = 0;
	while (column < view->columns) {
		const gui_terminal_cell *cell = &cells[column];
		lv_color_t foreground;
		size_t start, used = 0;

		if (cell->attributes & (GUI_TERMINAL_UNDERLINE | GUI_TERMINAL_STRIKETHROUGH))
			has_decor = true;
		if (cell->continuation || (cell->attributes & GUI_TERMINAL_HIDDEN) ||
		    (!cell->combining_count && (!cell->code || cell->code == ' '))) {
			column++;
			continue;
		}
		start = column;
		foreground = terminal_cell_fg_color(view, cell);
		if (terminal_cell_plain(cell)) {
			while (column < view->columns && used + 1U < sizeof(ui->run)) {
				const gui_terminal_cell *next = &cells[column];
				lv_color_t next_foreground;

				if (next->attributes &
				    (GUI_TERMINAL_UNDERLINE | GUI_TERMINAL_STRIKETHROUGH))
					has_decor = true;
				if (!terminal_cell_plain(next) ||
				    (next->attributes & GUI_TERMINAL_HIDDEN))
					break;
				if (!next->code || next->code == ' ') {
					ui->run[used++] = ' ';
					column++;
					continue;
				}
				next_foreground = terminal_cell_fg_color(view, next);
				if (!lv_color_eq(next_foreground, foreground))
					break;
				ui->run[used++] = (char)next->code;
				column++;
			}
			while (used && ui->run[used - 1U] == ' ')
				used--;
			if (used) {
				ui->run[used] = 0;
				terminal_text(ui, layer, x0 + (int32_t)start * width,
					      y, ui->run, used, foreground);
			}
			continue;
		}
		if (!terminal_draw_line_cell(ui, layer, x0 + (int32_t)column * width,
					     y, cell->code, foreground)) {
			char text[5 + 4 * GUI_TERMINAL_MAX_COMBINING];
			size_t length = terminal_encode(cell->code, text);

			for (size_t index = 0; index < cell->combining_count; index++)
				length += terminal_encode(cell->combining[index], text + length);
			terminal_text(ui, layer, x0 + (int32_t)column * width,
				      y, text, 2, foreground);
		}
		column++;
	}
	if (!has_decor)
		return;
	for (column = 0; column < view->columns; column++) {
		const gui_terminal_cell *cell = &cells[column];
		lv_color_t foreground, background;
		int32_t x = x0 + (int32_t)column * width;

		if (!(cell->attributes & (GUI_TERMINAL_UNDERLINE | GUI_TERMINAL_STRIKETHROUGH)) ||
		    (cell->attributes & GUI_TERMINAL_HIDDEN))
			continue;
		terminal_cell_colors(view, cell, &foreground, &background);
		if (cell->attributes & GUI_TERMINAL_UNDERLINE)
			terminal_fill(layer, x, y + height - stroke - 1,
				      x + width - 1, y + height - 2, foreground, LV_OPA_COVER, 0);
		if (cell->attributes & GUI_TERMINAL_STRIKETHROUGH)
			terminal_fill(layer, x, y + height / 2,
				      x + width - 1, y + height / 2 + stroke - 1,
				      foreground, LV_OPA_COVER, 0);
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
	uint64_t max_px = (uint64_t)app->history_count * (uint64_t)app->cell_height;
	uint64_t cur_px = (uint64_t)app->view_offset * (uint64_t)app->cell_height +
		(uint64_t)(app->scroll_pixels > 0 ? app->scroll_pixels : 0);
	int32_t track=(int32_t)(app->screen.rows*app->cell_height),thumb,top,x2;

	if (!app->history_count || !total || !max_px || track <= 0)
		return;
	if (cur_px > max_px)
		cur_px = max_px;
	thumb=(int32_t)((uint64_t)track*app->screen.rows/total);
	if(thumb<aux_m3_dp(TERMINAL_SCROLLBAR_MIN))thumb=aux_m3_dp(TERMINAL_SCROLLBAR_MIN);
	if(thumb>track)thumb=track;
	top = (int32_t)((uint64_t)(track - thumb) * (max_px - cur_px) / max_px);
	x2=area->x2-aux_m3_dp(4);
	terminal_fill(
		layer, x2 - aux_m3_dp(TERMINAL_SCROLLBAR_WIDTH) + 1,
		area->y1 + ui->pad + top, x2, area->y1 + ui->pad + top + thumb - 1,
		scheme->on_surface_variant,
		(app->view_offset || app->scroll_pixels) ? LV_OPA_60 : LV_OPA_30,
		LV_RADIUS_CIRCLE
	);
}

static void terminal_view_draw(lv_event_t *event)
{
	terminal_ui *ui = lv_event_get_user_data(event);
	lv_layer_t *layer = lv_event_get_layer(event);
	const gui_terminal *view = &ui->view_cells;
	lv_area_t area, saved_clip, grid_area, grid_clip;
	lv_color_t base;
	int32_t x0, y0, grid_x2, grid_y2, sub;
	int32_t height = (int32_t)ui->app.cell_height;

	if (!ui->view_valid || !view->columns || !view->rows)
		return;
	lv_obj_get_coords(ui->view, &area);
	x0 = area.x1 + ui->pad;
	y0 = area.y1 + ui->pad;
	grid_x2 = x0 + (int32_t)(view->columns * ui->app.cell_width) - 1;
	grid_y2 = y0 + (int32_t)(view->rows * ui->app.cell_height) - 1;
	sub = (int32_t)ui->app.scroll_pixels;
	base = terminal_lv(view->reverse_video ? view->default_foreground : view->default_background);
	terminal_fill(layer, area.x1, area.y1, area.x2, area.y2, base, LV_OPA_COVER, 0);
	saved_clip = layer->_clip_area;
	grid_area = (lv_area_t){ x0, y0, grid_x2, grid_y2 };
	grid_clip = (lv_area_t){
		.x1 = saved_clip.x1 > grid_area.x1 ? saved_clip.x1 : grid_area.x1,
		.y1 = saved_clip.y1 > grid_area.y1 ? saved_clip.y1 : grid_area.y1,
		.x2 = saved_clip.x2 < grid_area.x2 ? saved_clip.x2 : grid_area.x2,
		.y2 = saved_clip.y2 < grid_area.y2 ? saved_clip.y2 : grid_area.y2,
	};
	if (grid_clip.x2 >= grid_clip.x1 && grid_clip.y2 >= grid_clip.y1) {
		layer->_clip_area = grid_clip;
		if (sub > 0 && ui->peek_valid && ui->peek_row &&
		    ui->peek_columns == view->columns) {
			int32_t py = y0 + sub - height;

			if (py + height > grid_clip.y1 && py <= grid_clip.y2)
				terminal_draw_cells(ui, layer, view, ui->peek_row,
						    x0, py, base);
		}
		for (size_t row = 0; row < view->rows; row++) {
			int32_t y = y0 + sub + (int32_t)row * height;

			if (y + height <= grid_clip.y1 || y > grid_clip.y2)
				continue;
			terminal_draw_cells(ui, layer, view,
					    gui_terminal_cell_at(view, 0, row),
					    x0, y, base);
		}
		terminal_draw_cursor(ui, layer, view, x0, y0 + sub);
		layer->_clip_area = saved_clip;
	}
	if (saved_clip.x2 >= area.x2 - ui->pad)
		terminal_draw_scrollbar(ui, layer, &area);
	if (ui->app.selection_handles && terminal_selection_available(&ui->app)) {
		terminal_selection_point points[2] = {
			ui->app.selection_anchor, ui->app.selection_focus
		};
		uint64_t top = ui->app.history_sequence - ui->app.view_offset;
		int32_t radius = (int32_t)ui->app.cell_height / 3;

		for (unsigned i = 0; i < 2; i++) {
			if (points[i].line < top || points[i].line >= top + view->rows)
				continue;
			int32_t x = x0 + (int32_t)(points[i].column + (i ? 1 : 0)) * ui->app.cell_width;
			int32_t y = y0 + sub + (int32_t)(points[i].line - top + 1) * height;

			terminal_fill(layer, x - radius, y - radius, x + radius, y + radius,
				      aux_m3_scheme_current()->primary,
				      LV_OPA_COVER, LV_RADIUS_CIRCLE);
		}
	}
}

/* The grid takes whatever the view leaves inside its padding. */
static void terminal_ui_regrid(terminal_ui*ui){
	terminal_app*app=&ui->app;
	lv_area_t area;
	int32_t width,height;
	size_t columns,rows;
	lv_obj_get_coords(ui->view,&area);
	width=lv_area_get_width(&area)-ui->pad*2,height=lv_area_get_height(&area)-ui->pad*2;
	/* A host's column has no room yet while it is being built or is hidden. */
	if(ui->embedded&&(width<=0||height<=0))return;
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
	ui->drawn_valid = false;
	ui->peek_valid = false;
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
	lv_obj_set_style_bg_color(ui->view,scheme->surface_container_lowest,0);
	/* A host styles its own screen and Find, but for the scheme's marks in it. */
	if(ui->search_caret)lv_obj_set_style_bg_color(ui->search_caret,scheme->primary,0);
	if(ui->search_status)lv_obj_set_style_text_color(ui->search_status,scheme->error,0);
	if(ui->embedded)return;
	lv_obj_set_style_bg_color(ui->screen,scheme->surface_container_lowest,0);
	lv_obj_set_style_bg_color(ui->search,scheme->surface_container_high,0);
	lv_obj_set_style_text_color(ui->search,scheme->on_surface_variant,0);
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

static void terminal_serial_dialog_close(terminal_ui*ui){
	if(!ui->serial_dialog)return;
	aux_m3_dialog_close(ui->serial_dialog);
	ui->serial_dialog=NULL;
	ui->serial_port=NULL;
	ui->serial_baud=NULL;
	ui->serial_error=NULL;
}

static void terminal_serial_cancel(lv_event_t*event){
	terminal_serial_dialog_close(lv_event_get_user_data(event));
}

static void terminal_serial_apply(lv_event_t*event){
	terminal_ui*ui=lv_event_get_user_data(event);
	terminal_serial_settings settings;
	const char*port;
	unsigned selected;
	terminal_serial_settings_init(&settings);
	if(!ui->serial_port||!ui->serial_baud){
		if(ui->serial_error)lv_label_set_text(ui->serial_error,_("No serial port selected"));
		return;
	}
	port=lv_textarea_get_text(ui->serial_port);
	selected=lv_dropdown_get_selected(ui->serial_baud);
	if(!terminal_serial_port_valid(port)){
		lv_label_set_text(ui->serial_error,_("Enter a serial device under /dev"));
		return;
	}
	if(selected>=terminal_serial_baud_count){
		lv_label_set_text(ui->serial_error,_("Select a baud rate"));
		return;
	}
	strlcpy(settings.port,port,sizeof(settings.port));
	settings.speed=terminal_serial_bauds[selected];
	(void)terminal_serial_settings_save(&settings);
	if(terminal_app_open_serial(&ui->app,settings.port,settings.speed)<0){
		lv_label_set_text(ui->serial_error,strerror(errno));
		lv_obj_remove_flag(ui->serial_error, LV_OBJ_FLAG_HIDDEN);
		return;
	}
	terminal_serial_dialog_close(ui);
}

static void terminal_serial_dialog_open(terminal_ui*ui){
	terminal_serial_settings settings;
	char(*ports)[TERMINAL_SERIAL_PATH_MAX];
	char options[512],hint[512];
	size_t count,used=0;
	lv_obj_t*field,*button,*label;
	if(ui->serial_dialog)return;
	terminal_serial_settings_load(&settings);
	ui->serial_dialog=aux_m3_dialog(ui->screen,_("Open serial port"),NULL);
	/* The dialog floats over the grid; it must not take a flex slot from it. */
	lv_obj_add_flag(ui->serial_dialog,LV_OBJ_FLAG_IGNORE_LAYOUT);
	field=aux_m3_text_field(ui->serial_dialog,_("Serial port"),TERMINAL_SERIAL_PORT_DEFAULT);
	ui->serial_port=aux_m3_text_field_input(field);
	lv_textarea_set_text(ui->serial_port,settings.port);
	(void)aux_lv_set_accessible_name(ui->serial_port,_("Serial port"));
	ports=malloc(32U*TERMINAL_SERIAL_PATH_MAX);
	count=ports?terminal_serial_ports(ports,32U):0;
	hint[0]=0;
	for(size_t index=0;index<count;index++){
		int written=snprintf(hint+used,sizeof(hint)-used,"%s%s",used?", ":"",ports[index]);
		if(written<0||(size_t)written>=sizeof(hint)-used)break;
		used+=(size_t)written;
	}
	free(ports);
	if(count){
		label=aux_m3_text(ui->serial_dialog,AUX_M3_TEXT_BODY_SMALL,"");
		snprintf(options,sizeof(options),_("Discovered: %s"),hint);
		lv_label_set_text(label,options);
		lv_obj_set_width(label, LV_PCT(100));
		lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
		aux_m3_text_set_variant(label);
	}
	label=aux_m3_text(ui->serial_dialog,AUX_M3_TEXT_BODY_SMALL,_("Baud rate"));
	aux_m3_text_set_variant(label);
	ui->serial_baud=lv_dropdown_create(ui->serial_dialog);
	options[0]=0,used=0;
	for(size_t index=0;index<terminal_serial_baud_count;index++){
		int written=snprintf(
			options+used,sizeof(options)-used,"%s%u",index?"\n":"",
			terminal_serial_bauds[index]
		);
		if(written<0||(size_t)written>=sizeof(options)-used)break;
		used+=(size_t)written;
	}
	lv_dropdown_set_options(ui->serial_baud,options);
	for(size_t index=0;index<terminal_serial_baud_count;index++)
		if(terminal_serial_bauds[index]==settings.speed)
			lv_dropdown_set_selected(ui->serial_baud,(uint32_t)index);
	lv_obj_set_width(ui->serial_baud,LV_PCT(100));
	(void)aux_lv_set_accessible_name(ui->serial_baud,_("Baud rate"));
	ui->serial_error=aux_m3_text(ui->serial_dialog,AUX_M3_TEXT_BODY_SMALL,"");
	lv_obj_set_style_text_color(ui->serial_error,aux_m3_scheme_current()->error,0);
	lv_obj_set_width(ui->serial_error, LV_PCT(100));
	lv_label_set_long_mode(ui->serial_error, LV_LABEL_LONG_WRAP);
	lv_obj_add_flag(ui->serial_error, LV_OBJ_FLAG_HIDDEN);
	button=aux_m3_dialog_action(ui->serial_dialog,_("Cancel"));
	lv_obj_add_event_cb(button,terminal_serial_cancel,LV_EVENT_CLICKED,ui);
	button=aux_m3_dialog_action(ui->serial_dialog,_("Connect"));
	lv_obj_add_event_cb(button,terminal_serial_apply,LV_EVENT_CLICKED,ui);
}

static void terminal_serial_open_clicked(lv_event_t*event){
	terminal_serial_dialog_open(lv_event_get_user_data(event));
}

static void terminal_build(terminal_ui*ui){
	lv_obj_t*bar;
	ui->screen=(lv_obj_t*)aux_lv_window_screen(ui->window);
	lv_obj_remove_flag(ui->screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_pad_all(ui->screen,0,0);
	lv_obj_set_style_bg_opa(ui->screen,LV_OPA_COVER,0);
	lv_obj_set_flex_flow(ui->screen,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(ui->screen,0,0);
	bar=aux_m3_app_bar(ui->screen,NULL,ui->app.title);
	ui->bar=bar;
	ui->title=aux_m3_app_bar_title(bar);
	ui->serial_action=aux_m3_app_bar_action(bar,LV_SYMBOL_DRIVE,NULL);
	(void)aux_lv_set_accessible_name(ui->serial_action,_("Open serial port"));
	lv_obj_add_event_cb(ui->serial_action,terminal_serial_open_clicked,LV_EVENT_CLICKED,ui);
	ui->view=lv_obj_create(ui->screen);
	lv_obj_set_width(ui->view,LV_PCT(100));
	lv_obj_set_flex_grow(ui->view,1);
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

static uint32_t terminal_pinch_distance(const terminal_app *app)
{
	int64_t dx = app->touch[0].x - app->touch[1].x;
	int64_t dy = app->touch[0].y - app->touch[1].y;
	uint64_t sq = (uint64_t)(dx * dx + dy * dy);
	uint64_t r = 0, bit = 1ULL << 62;

	while (bit > sq)
		bit >>= 2;
	while (bit) {
		if (sq >= r + bit) {
			sq -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	return (uint32_t)r;
}

static void terminal_ui_set_font_px(terminal_ui *ui, uint32_t px)
{
	if (px < 8U)
		px = 8U;
	if (px > 28U)
		px = 28U;
	if (px == ui->font_px && ui->font)
		return;
	ui->font_px = px;
	ui->font = aux_lv_font_mono_px(px);
	ui->app.cell_width = (uint32_t)lv_font_get_glyph_width(ui->font, 'M', 0) ?: 1U;
	ui->app.cell_height = (uint32_t)lv_font_get_line_height(ui->font) ?: 1U;
	ui->drawn_valid = false;
	ui->peek_valid = false;
	terminal_ui_regrid(ui);
	ui->app.dirty = true;
	lv_obj_invalidate(ui->view);
}

/* The search bar is LVGL's to answer; everything else on the grid is the terminal's, and true. */
static bool terminal_ui_pointer(terminal_ui*ui,const struct window_event*event){
	const struct window_event_input*input=&event->input;
	bool overlay = ui->screen && aux_m3_overlay_open(lv_obj_get_display(ui->screen));
	bool inside = !overlay && !ui->serial_dialog &&
		terminal_point_in(ui->view, input->local_x, input->local_y) &&
		!terminal_point_in(ui->search, input->local_x, input->local_y);
	bool touch=event->type>=WINDOW_EVENT_TOUCH_DOWN&&event->type<=WINDOW_EVENT_TOUCH_CANCEL;
	int result;
	bool press=event->type==WINDOW_EVENT_TOUCH_DOWN||
		(event->type==WINDOW_EVENT_POINTER_BUTTON&&input->input_value);
	if (overlay) {
		ui->pointer_captured = false;
		ui->pinch_active = false;
		ui->tap_candidate = false;
		return false;
	}
	switch(event->type){
	case WINDOW_EVENT_POINTER_ENTER:return false;
	/* A press on the grid keeps the pointer until it lifts, wherever it goes meanwhile. */
	case WINDOW_EVENT_POINTER_BUTTON:case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_UP:
		if(press){
			if(!inside)return false;
			ui->pointer_captured=true;
			if (event->type == WINDOW_EVENT_TOUCH_DOWN && !ui->app.touch[0].down &&
			    !ui->app.touch[1].down) {
				ui->tap_x = input->local_x;
				ui->tap_y = input->local_y;
				ui->tap_candidate = true;
			}
		}else{
			if(!ui->pointer_captured)return false;
			if(!touch)ui->pointer_captured=false;
		}
		break;
	case WINDOW_EVENT_POINTER_MOTION:case WINDOW_EVENT_TOUCH_MOTION:
		if(!inside&&!ui->pointer_captured)return false;
		if (event->type == WINDOW_EVENT_TOUCH_MOTION && ui->tap_candidate) {
			int64_t dx = input->local_x - ui->tap_x;
			int64_t dy = input->local_y - ui->tap_y;
			int64_t limit = (int64_t)aux_m3_dp(14);

			if (dx * dx + dy * dy > limit * limit)
				ui->tap_candidate = false;
		}
		break;
	case WINDOW_EVENT_POINTER_AXIS:
		if(!inside)return false;
		break;
	default:
		ui->pointer_captured=false;
		ui->pinch_active = false;
		ui->tap_candidate = false;
		break;
	}
	result=touch?terminal_app_touch_event(&ui->app,event):terminal_app_pointer_event(&ui->app,event);
	if (touch) {
		bool two = ui->app.touch[0].down && ui->app.touch[1].down;

		if (two) {
			uint32_t dist = terminal_pinch_distance(&ui->app);

			ui->tap_candidate = false;
			if (!ui->pinch_active) {
				if (dist >= 20U) {
					ui->pinch_active = true;
					ui->pinch_start_dist = dist;
					ui->pinch_start_px = ui->font_px ?: TERMINAL_FONT_PX;
					ui->app.velocity = 0;
				}
			} else if (ui->pinch_start_dist > 0U && dist > 0U) {
				uint32_t target_px = (uint32_t)(((uint64_t)ui->pinch_start_px *
								 dist + ui->pinch_start_dist / 2U) /
								ui->pinch_start_dist);
				terminal_ui_set_font_px(ui, target_px);
			}
		} else {
			if (ui->pinch_active && !ui->app.touch[0].down && !ui->app.touch[1].down)
				ui->pinch_active = false;
			if (event->type == WINDOW_EVENT_TOUCH_UP && ui->tap_candidate &&
			    !ui->pinch_active && !ui->app.touch[0].down && !ui->app.touch[1].down &&
			    ui->wm_socket[0]) {
				(void)gui_wm_client_ime_show(ui->wm_socket,
							     aux_lv_window_id(ui->window));
				ui->ime_visible = true;
			}
			if (!ui->app.touch[0].down && !ui->app.touch[1].down)
				ui->tap_candidate = false;
		}
		ui->pointer_captured = ui->app.touch[0].down || ui->app.touch[1].down;
	}
	if(result<0)terminal_ui_fail(ui);
	return true;
}

static void terminal_ui_back(terminal_ui*ui){
	if (aux_m3_handle_back(aux_lv_window_display(ui->window)))
		return;
	if(ui->app.search_active){
		terminal_app_search_close(&ui->app);
		return;
	}
	if(ui->phone&&ui->wm_socket[0])(void)gui_wm_client_minimize(ui->wm_socket,aux_lv_window_id(ui->window),0);
}

static void terminal_ui_sync(terminal_ui *ui);

static bool terminal_ui_scrolling(const terminal_ui *ui)
{
	const terminal_app *app = &ui->app;

	return app->touch[0].down || app->touch[1].down || app->velocity != 0;
}

static bool terminal_ui_continuous(const terminal_ui *ui, uint64_t now)
{
	if (terminal_ui_scrolling(ui))
		return true;
	return !ui->app.window_ops && ui->activity_burst_until_ms &&
	       now < ui->activity_burst_until_ms;
}

static void terminal_ui_snapshot_cells(terminal_ui *ui)
{
	const terminal_app *app = &ui->app;
	size_t count = app->screen.columns * app->screen.rows;

	if (!count || !app->view_cells)
		return;
	if (ui->prev_cell_count != count) {
		gui_terminal_cell *grown = realloc(ui->prev_cells, count * sizeof(*grown));

		if (!grown)
			return;
		ui->prev_cells = grown;
		ui->prev_cell_count = count;
	}
	memcpy(ui->prev_cells, app->view_cells, count * sizeof(*ui->prev_cells));
}

/* The host's tree would be replaced by ours; its reader gets the output as a label's text. */
static int terminal_ui_publish(terminal_ui *ui)
{
	const char *text;

	if (!ui->embedded)
		return terminal_accessibility_publish(&ui->app);
	/* A label's name is cut at this many bytes, from its front. */
	if (!ui->reader || !(text = terminal_accessibility_text(&ui->app, TERMINAL_READER_BYTES)))
		return 0;
	if (strcmp(lv_label_get_text(ui->reader), text))
		lv_label_set_text(ui->reader, text);
	return 0;
}

static void terminal_ui_flush_accessibility(terminal_ui *ui)
{
	if (!ui->accessibility_dirty)
		return;
	ui->accessibility_dirty = false;
	if (terminal_ui_publish(ui) < 0)
		terminal_ui_fail(ui);
	else
		ui->last_a11y_ms = terminal_now_ms();
}

/*
 * Keys reach the terminal untranslated; LVGL has no keypad here. Pointer
 * input is shared with the search bar, and the rest is the model's.
 */
static void terminal_ui_observe(void*opaque,aux_lv_window*window,const struct window_event*event){
	terminal_ui*ui=opaque;
	int result=0;
	(void)window;
	if(!ui->started||ui->error)return;
	if(event->flags&WINDOW_EVENT_OVERFLOW)ui->pointer_captured=false;
	switch(event->type){
	case WINDOW_EVENT_FRAME_OPPORTUNITY:
		if (!ui->app.client->activity ||
		    window_activity_accepts_input(ui->app.client->activity)) {
			if (terminal_app_touch_tick(&ui->app, terminal_now_ms()) < 0) {
				terminal_ui_fail(ui);
				return;
			}
		}
		terminal_ui_sync(ui);
		return;
	case WINDOW_EVENT_ACTIVITY:
		if(event->activity.state==WINDOW_ACTIVITY_PAUSED||
			event->activity.state==WINDOW_ACTIVITY_STOPPED||
			(event->flags&WINDOW_EVENT_OVERFLOW)){
			ui->pointer_captured=false;
			terminal_app_input_lost(&ui->app);
		}
		if (event->activity.state == WINDOW_ACTIVITY_STOPPED ||
		    event->activity.state == WINDOW_ACTIVITY_DESTROYED ||
		    (event->flags & WINDOW_EVENT_OVERFLOW)) {
			ui->presented = false;
			ui->drawn_valid = false;
		}
		if(event->activity.state==WINDOW_ACTIVITY_STARTED)ui->app.dirty=true;
		return;
	case WINDOW_EVENT_POINTER_ENTER:case WINDOW_EVENT_POINTER_LEAVE:case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:case WINDOW_EVENT_POINTER_AXIS:case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_MOTION:case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(event->flags&WINDOW_EVENT_OVERFLOW)terminal_app_input_lost(&ui->app);
		terminal_ui_pointer(ui,event);
		return;
	case WINDOW_EVENT_KEYBOARD_KEY:
		/* A phone's Back closes Find, or else sends the terminal to the background. */
		if(event->input.input_type==EV_KEY&&event->input.input_code==KEY_ESC&&
		   event->input.input_value==1&&ui->serial_dialog){
			terminal_serial_dialog_close(ui);
			return;
		}
		/* The dialog's own text fields and dropdown take the keys while it is open. */
		if(ui->serial_dialog)return;
		if(event->input.input_type==EV_KEY&&event->input.input_code==KEY_BACK){
			if(event->input.input_value==1)terminal_ui_back(ui);
			return;
		}
		result=terminal_app_handle_event(&ui->app,event);
		break;
	default:
		result=terminal_app_handle_event(&ui->app,event);
		break;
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
static void terminal_ui_sync(terminal_ui *ui)
{
	const aux_m3_scheme *scheme = aux_m3_scheme_current();
	terminal_app *app = &ui->app;
	lv_area_t area;
	int32_t x0, y0, grid_w, grid_h;
	int64_t new_pos_px, dy;
	bool scroll_blitted = false;
	bool cursor_now;

	if (!app->dirty && !app->serial_request)
		return;
	app->dirty = false;
	if (app->clipboard_failed) {
		app->clipboard_failed = false;
		aux_m3_snackbar_show(lv_obj_get_display(ui->screen),
				     _("System clipboard unavailable"), NULL, NULL, NULL, 2500);
	}
	if (ui->serial_action) {
		lv_area_t action;

		lv_obj_get_coords(ui->serial_action, &action);
		app->serial_action_frame.x = action.x1;
		app->serial_action_frame.y = action.y1;
		app->serial_action_frame.width = (uint32_t)lv_area_get_width(&action);
		app->serial_action_frame.height = (uint32_t)lv_area_get_height(&action);
	}
	if (app->serial_request) {
		app->serial_request = false;
		ui->drawn_valid = false;
		terminal_serial_dialog_open(ui);
	}
	if (ui->title && strcmp(lv_label_get_text(ui->title), app->title))
		lv_label_set_text(ui->title, app->title);
	ui->view_valid = terminal_app_build_view(app, &ui->view_cells) == 0;
	if (ui->view_valid && app->scroll_pixels > 0 &&
	    app->view_offset < app->history_count && app->screen.columns) {
		if (ui->peek_columns != app->screen.columns) {
			gui_terminal_cell *grown = realloc(
				ui->peek_row, app->screen.columns * sizeof(*grown)
			);
			if (grown) {
				ui->peek_row = grown;
				ui->peek_columns = app->screen.columns;
			}
		}
		if (ui->peek_row && ui->peek_columns == app->screen.columns) {
			uint64_t peek_seq = app->history_sequence - app->view_offset - 1U;
			const gui_terminal_cell *line = terminal_line_at(app, peek_seq);

			if (line) {
				memcpy(ui->peek_row, line,
				       app->screen.columns * sizeof(*ui->peek_row));
				ui->peek_valid = true;
			} else {
				ui->peek_valid = false;
			}
		} else {
			ui->peek_valid = false;
		}
	} else {
		ui->peek_valid = false;
	}
	lv_obj_get_coords(ui->view, &area);
	x0 = area.x1 + ui->pad;
	y0 = area.y1 + ui->pad;
	grid_w = (int32_t)(app->screen.columns * app->cell_width);
	grid_h = (int32_t)(app->screen.rows * app->cell_height);
	uint64_t new_top = app->history_sequence - app->view_offset;
	new_pos_px = (int64_t)new_top * (int64_t)app->cell_height - app->scroll_pixels;
	dy = ui->drawn_pos_px - new_pos_px;
	cursor_now = !app->view_offset && !app->search_active && app->screen.cursor_visible;
	bool overlay_open = ui->screen && aux_m3_overlay_open(lv_obj_get_display(ui->screen));
	bool can_blit_base = ui->drawn_valid && ui->presented && !overlay_open && !ui->embedded &&
		!app->search_active && !app->selection_valid && !app->selection_handles &&
		!ui->serial_dialog && !ui->handle_count && !app->screen.alternate_active &&
		app->screen.columns == ui->drawn_cols && app->screen.rows == ui->drawn_rows &&
		grid_w > 0 && grid_h > 0 && dy != 0 && llabs(dy) < (int64_t)grid_h;
	if (can_blit_base && !app->content_mutated &&
	    app->history_sequence == ui->drawn_history_sequence &&
	    aux_lv_window_scroll_rect(ui->window, x0, y0,
				      (uint32_t)grid_w, (uint32_t)grid_h, (int32_t)dy) == 0) {
		lv_area_t strip = {
			.x1 = x0,
			.x2 = x0 + grid_w - 1,
			.y1 = dy > 0 ? y0 : y0 + grid_h + (int32_t)dy,
			.y2 = dy > 0 ? y0 + (int32_t)dy - 1 : y0 + grid_h - 1,
		};

		lv_obj_invalidate_area(ui->view, &strip);
		if (ui->drawn_cursor_visible) {
			int32_t cy1 = y0 + (int32_t)ui->drawn_scroll_pixels +
				      (int32_t)(ui->drawn_cursor_row * app->cell_height) +
				      (int32_t)dy;
			int32_t cy2 = cy1 + (int32_t)app->cell_height - 1;

			if (cy1 < y0)
				cy1 = y0;
			if (cy2 > y0 + grid_h - 1)
				cy2 = y0 + grid_h - 1;
			if (cy2 >= cy1) {
				lv_area_t c = { x0, cy1, x0 + grid_w - 1, cy2 };
				lv_obj_invalidate_area(ui->view, &c);
			}
		}
		if (cursor_now) {
			int32_t cy1 = y0 + (int32_t)app->scroll_pixels +
				      (int32_t)(app->screen.cursor_row * app->cell_height);
			int32_t cy2 = cy1 + (int32_t)app->cell_height - 1;

			if (cy1 < y0)
				cy1 = y0;
			if (cy2 > y0 + grid_h - 1)
				cy2 = y0 + grid_h - 1;
			if (cy2 >= cy1) {
				lv_area_t c = { x0, cy1, x0 + grid_w - 1, cy2 };
				lv_obj_invalidate_area(ui->view, &c);
			}
		}
		memset(app->damage, 0, app->screen.rows * sizeof(*app->damage));
		scroll_blitted = true;
	} else if (can_blit_base && !app->view_offset && !app->scroll_pixels &&
		   !ui->drawn_scroll_pixels && new_top > ui->drawn_top &&
		   (new_top - ui->drawn_top) < app->screen.rows &&
		   ui->prev_cells &&
		   ui->prev_cell_count == app->screen.columns * app->screen.rows &&
		   aux_lv_window_scroll_rect(ui->window, x0, y0,
					     (uint32_t)grid_w, (uint32_t)grid_h,
					     (int32_t)dy) == 0) {
		size_t shift_rows = (size_t)(new_top - ui->drawn_top);
		size_t keep_rows = app->screen.rows - shift_rows;
		size_t row_bytes = app->screen.columns * sizeof(gui_terminal_cell);
		lv_area_t strip = {
			.x1 = x0,
			.x2 = x0 + grid_w - 1,
			.y1 = y0 + (int32_t)(keep_rows * app->cell_height),
			.y2 = y0 + grid_h - 1,
		};

		lv_obj_invalidate_area(ui->view, &strip);
		for (size_t row = 0; row < keep_rows; row++) {
			bool row_changed = memcmp(
				&app->view_cells[row * app->screen.columns],
				&ui->prev_cells[(row + shift_rows) * app->screen.columns],
				row_bytes
			) != 0;
			bool old_cursor = ui->drawn_cursor_visible &&
					  ui->drawn_cursor_row == row + shift_rows;
			bool new_cursor = cursor_now && app->screen.cursor_row == row;

			if (!row_changed && !old_cursor && !new_cursor)
				continue;
			lv_area_t r = {
				x0,
				y0 + (int32_t)(row * app->cell_height),
				x0 + grid_w - 1,
				y0 + (int32_t)((row + 1U) * app->cell_height) - 1,
			};
			lv_obj_invalidate_area(ui->view, &r);
		}
		memset(app->damage, 0, app->screen.rows * sizeof(*app->damage));
		scroll_blitted = true;
	}
	if (!scroll_blitted) {
		if (!ui->drawn_valid || app->scroll_pixels != ui->drawn_scroll_pixels) {
			lv_area_t full = {
				area.x1, y0, area.x2, y0 + grid_h - 1
			};

			if (full.y2 >= full.y1)
				lv_obj_invalidate_area(ui->view, &full);
			memset(app->damage, 0, app->screen.rows * sizeof(*app->damage));
		} else {
			size_t row = 0;

			while (row < app->screen.rows) {
				size_t end;
				lv_area_t damage = area;

				if (!app->damage[row]) {
					row++;
					continue;
				}
				end = row;
				while (end < app->screen.rows && app->damage[end]) {
					app->damage[end] = false;
					end++;
				}
				damage.y1 = y0 + (int32_t)app->scroll_pixels +
					    (int32_t)(row * app->cell_height);
				damage.y2 = y0 + (int32_t)app->scroll_pixels +
					    (int32_t)(end * app->cell_height) - 1;
				if (damage.y1 < y0)
					damage.y1 = y0;
				if (damage.y2 > y0 + grid_h - 1)
					damage.y2 = y0 + grid_h - 1;
				if (damage.y2 >= damage.y1)
					lv_obj_invalidate_area(ui->view, &damage);
				row = end;
			}
		}
	}
	terminal_ui_ensure_text_arena(ui, app->screen.rows, app->screen.columns);
	if (app->history_count || ui->drawn_had_history) {
		lv_area_t scrollbar = area;

		scrollbar.x1 = area.x2 - ui->pad + 1;
		lv_obj_invalidate_area(ui->view, &scrollbar);
	}
	if (ui->presented) {
		ui->drawn_pos_px = new_pos_px;
		ui->drawn_scroll_pixels = app->scroll_pixels;
		ui->drawn_history_sequence = app->history_sequence;
		ui->drawn_top = new_top;
		ui->drawn_cols = app->screen.columns;
		ui->drawn_rows = app->screen.rows;
		ui->drawn_cursor_visible = cursor_now;
		ui->drawn_cursor_row = app->screen.cursor_row;
		ui->drawn_had_history = app->history_count != 0;
		ui->drawn_valid = ui->view_valid && !app->search_active &&
			!ui->serial_dialog && !overlay_open;
		if (ui->drawn_valid && !app->screen.alternate_active)
			terminal_ui_snapshot_cells(ui);
	}
	if (!app->window_ops && (dy != 0 || app->content_mutated))
		ui->activity_burst_until_ms = terminal_now_ms() + 60U;
	app->content_mutated = false;
	for (unsigned i = 0; i < ui->handle_count; i++)
		lv_obj_invalidate_area(ui->view, &ui->handles[i]);
	ui->handle_count = 0;
	if (app->selection_handles && terminal_selection_available(app)) {
		terminal_selection_point points[2] = {
			app->selection_anchor, app->selection_focus
		};
		uint64_t top = app->history_sequence - app->view_offset;
		int32_t radius = (int32_t)app->cell_height / 3;

		for (unsigned i = 0; i < 2; i++) {
			if (points[i].line < top || points[i].line >= top + app->screen.rows)
				continue;
			int32_t x = x0 + (int32_t)(points[i].column + (i ? 1 : 0)) * app->cell_width;
			int32_t y = y0 + (int32_t)app->scroll_pixels +
				    (int32_t)(points[i].line - top + 1) * app->cell_height;

			ui->handles[ui->handle_count] = (lv_area_t){
				x - radius, y - radius, x + radius, y + radius
			};
			lv_obj_invalidate_area(ui->view, &ui->handles[ui->handle_count++]);
		}
	}
	if (app->search_active && ui->search) {
		bool empty = !app->search_length;

		lv_obj_remove_flag(ui->search, LV_OBJ_FLAG_HIDDEN);
		lv_label_set_text(ui->search_text,
				  empty ? _("Search scrollback") : app->search_query);
		lv_obj_set_style_text_color(ui->search_text,
					    empty ? scheme->on_surface_variant : scheme->on_surface,
					    0);
		lv_obj_move_to_index(ui->search_caret, empty ? 0 : -1);
		lv_label_set_text(ui->search_status,
				  app->search_not_found ? _("No matches") : "");
		lv_obj_update_layout(ui->screen);
		lv_obj_scroll_to_x(ui->search_field, LV_COORD_MAX, LV_ANIM_OFF);
		terminal_ui_search_layout(ui);
	} else {
		if (ui->search)
			lv_obj_add_flag(ui->search, LV_OBJ_FLAG_HIDDEN);
		memset(&app->search_layout, 0, sizeof(app->search_layout));
	}
	if (!app->window_ops && app->running && !app->search_active) {
		uint64_t now = terminal_now_ms();

		if (terminal_ui_continuous(ui, now) ||
		    (ui->last_a11y_ms && now >= ui->last_a11y_ms &&
		     now - ui->last_a11y_ms < 200U)) {
			ui->accessibility_dirty = true;
			ui->accessibility_due_ms = now + 200U;
		} else {
			ui->accessibility_dirty = false;
			if (terminal_ui_publish(ui) < 0)
				terminal_ui_fail(ui);
			else
				ui->last_a11y_ms = now;
		}
	} else {
		ui->accessibility_dirty = false;
		if (terminal_ui_publish(ui) < 0)
			terminal_ui_fail(ui);
	}
}

static void terminal_ui_sync_ime(terminal_ui*ui){
	bool requested;

	if (!ui->presented)
		return;
	requested = terminal_app_wants_ime(&ui->app);
	/* With no window manager named there is nobody to show it. */
	if(requested==ui->ime_visible||!ui->wm_socket[0])return;
	if(requested)(void)gui_wm_client_ime_show(ui->wm_socket,aux_lv_window_id(ui->window));
	else (void)gui_wm_client_ime_hide(ui->wm_socket,aux_lv_window_id(ui->window));
	ui->ime_visible=requested;
}

static aux_theme_pack*terminal_ui_pack(terminal_ui*ui,shell_prefs_theme kind){
	const char*id=ui->theme_pack[0]?ui->theme_pack:shell_prefs_theme_pack_default(kind);
	aux_theme_pack*pack=aux_theme_pack_load(id);
	if(!pack&&strcmp(id,shell_prefs_theme_pack_default(kind)))
		pack=aux_theme_pack_load(shell_prefs_theme_pack_default(kind));
	if(!ui->theme_pack[0])
		snprintf(ui->theme_pack,sizeof(ui->theme_pack),"%s",id);
	return pack;
}

static void terminal_ui_apply_pack_sheet(terminal_ui *ui, aux_theme_pack *pack)
{
	if (pack && aux_theme_pack_sheet(pack) &&
	    aux_css_apply(aux_theme_pack_sheet(pack), ui->screen) < 0)
		fprintf(stderr, "terminal: theme %s: %s\n",
			aux_theme_pack_id(pack), strerror(errno));
}

static void terminal_ui_apply_theme(terminal_ui *ui, shell_prefs_theme kind)
{
	lv_display_t *display = lv_obj_get_display(ui->screen);
	aux_theme_pack *pack = terminal_ui_pack(ui, kind);

	if (!(pack ? aux_m3_theme_init_pack(display, pack) : aux_m3_theme_init(display, kind))) {
		aux_theme_pack_release(pack);
		return;
	}
	aux_lv_fonts_apply(display);
	ui->theme = kind;
	if (ui->view) {
		terminal_ui_style(ui);
		terminal_ui_apply_scheme(ui);
		terminal_ui_apply_pack_sheet(ui, pack);
	}
	aux_theme_pack_release(pack);
}

/* The saved theme and language, looked at when the session says they changed. */
static void terminal_prefs_check(terminal_ui*ui){
	shell_prefs prefs;
	shell_prefs_init(&prefs);
	if(shell_prefs_load(&prefs,NULL)==0&&(prefs.theme!=ui->theme||
		strcmp(prefs.theme_pack,ui->theme_pack))){
		snprintf(ui->theme_pack,sizeof(ui->theme_pack),"%s",prefs.theme_pack);
		terminal_ui_apply_theme(ui,prefs.theme);
	}
	if(gui_i18n_sync_prefs(NULL)){
		if(ui->app.title_is_default){
			strlcpy(ui->app.title,_("Terminal"),sizeof(ui->app.title));
			(void)gui_window_client_set_title(ui->app.client,ui->app.title);
		}
		ui->app.dirty=true;
	}
}

static void terminal_prefs_saved(int bus,int watch,const ipcbus_message*message,void*userdata){
	terminal_ui*ui=userdata;
	(void)bus,(void)watch;
	if(shell_prefs_changed(message)){
		ui->prefs_due=true;
		gui_window_interrupt();
	}
}

/* Retry reads while the subscription is unavailable. */
static void terminal_prefs_tick(lv_timer_t*timer){
	terminal_prefs_check(lv_timer_get_user_data(timer));
}

/*
 * A window sized for the requested grid at the face's cell size, within the
 * output and centred on it.
 */
int terminal_ui_open(terminal_ui*ui,uint32_t dpi,const gui_window_caps*caps,shell_prefs_theme theme){
	struct aux_lv_window_create create;
	aux_theme_pack *pack;
	lv_display_t *display;
	uint64_t width,height;
	if(!ui||!caps||!ui->app.initialized){errno=EINVAL;return -1;}
	if(aux_lv_init()<0||aux_lv_fonts_init()<0)return -1;
	ui->font_px = TERMINAL_FONT_PX;
	ui->font = aux_lv_font_mono_px(ui->font_px);
	ui->app.cell_width=(uint32_t)lv_font_get_glyph_width(ui->font,'M',0)?:1U;
	ui->app.cell_height=(uint32_t)lv_font_get_line_height(ui->font)?:1U;
	ui->pad=(int32_t)shell_prefs_px(TERMINAL_PAD);
	width=ui->app.requested_columns*ui->app.cell_width+(uint64_t)ui->pad*2U;
	height=ui->app.requested_rows*ui->app.cell_height+(uint64_t)ui->pad*2U+
		(uint64_t)shell_prefs_px(TERMINAL_BAR_HEIGHT_DP);
	if(caps->width&&width>caps->width)width=caps->width;
	if(caps->height&&height>caps->height)height=caps->height;
	int64_t win_x=caps->width?(int64_t)(caps->width-width)/2:0;
	int64_t win_y=caps->height?(int64_t)(caps->height-height)/2:0;
	bool decorated=true;
	if(ui->phone&&!ui->app.window_ops&&caps->width&&caps->height&&ui->wm_socket[0]){
		uint32_t left=0,right=caps->width,top=0,bottom=0;
		gui_safe_insets safe={0};
		bool have_work=gui_wm_client_workarea(ui->wm_socket,&top,&bottom)==0;
		if(gui_wm_client_safe_area(ui->wm_socket,&safe)==0){
			left=safe.left;
			right=caps->width>safe.right?caps->width-safe.right:0;
			if(top<safe.top)top=safe.top;
			if(bottom<safe.bottom)bottom=safe.bottom;
		}
		if (!have_work) {
			shell_prefs prefs;

			shell_prefs_init(&prefs);
			(void)shell_prefs_load(&prefs, NULL);
			prefs.dpi = dpi;
			shell_prefs_safe_area(&prefs, caps->width, caps->height, 0, &top, &bottom);
			if (top < safe.top)
				top = safe.top;
			if (bottom < safe.bottom)
				bottom = safe.bottom;
		}
		if (right > left && caps->height > top + bottom) {
			gui_wm_ime_status ime_status = { 0 };
			bool ime_unknown = gui_wm_client_ime_status(ui->wm_socket, &ime_status) < 0;

			if (ime_unknown || !ime_status.keyboard) {
				uint32_t ime_h = shell_prefs_scale(266U, dpi);

				if (caps->height && ime_h > (caps->height * 42U) / 100U)
					ime_h = (caps->height * 42U) / 100U;
				if (caps->height > top + bottom + ime_h)
					bottom += ime_h;
			}
			win_x = (int64_t)left;
			win_y = (int64_t)top;
			width = right - left;
			height = caps->height - top - bottom;
			decorated = false;
		}
	}
	create=(struct aux_lv_window_create){
		.output=ui->app.output,
		.x=win_x,
		.y=win_y,
		.width=(uint32_t)width,
		.height=(uint32_t)height,
		.dpi=dpi,
		.title=ui->app.title,
		.application="terminal",
		.decorated=decorated,
		.disable_keypad=true,
		.disable_cursor=true,
		.partial_flush=caps&&caps->eink,
		.start_hidden=true,
		.activity=ui->app.window_ops==NULL,
		.own_accessibility=true,
		.event_observer=terminal_ui_observe,
		.event_opaque=ui,
		.ops=ui->app.window_ops,
		.ops_opaque=ui->app.window_opaque,
	};
	if(!(ui->window=aux_lv_window_create(&create)))return -1;
	ui->app.client=aux_lv_window_client(ui->window);
	ui->app.window_alive=true;
	aux_lv_window_set_refresh(ui->window,false);
	ui->screen=(lv_obj_t*)aux_lv_window_screen(ui->window);
	display = lv_obj_get_display(ui->screen);
	lv_display_add_event_cb(display, terminal_ui_refr_ready, LV_EVENT_REFR_READY, ui);
	pack = terminal_ui_pack(ui, theme);
	if (pack ? aux_m3_theme_init_pack(display, pack) :
		   aux_m3_theme_init(display, theme)) {
		aux_lv_fonts_apply(display);
		ui->theme = theme;
	}
	lv_theme_apply(ui->screen);
	terminal_build(ui);
	terminal_ui_apply_pack_sheet(ui, pack);
	aux_theme_pack_release(pack);
	lv_obj_update_layout(ui->screen);
	terminal_ui_regrid(ui);
	terminal_ui_apply_scheme(ui);
	return 0;
}

int terminal_ui_start(terminal_ui*ui){
	size_t columns=ui->app.terminal_frame.width/ui->app.cell_width;
	size_t rows=ui->app.terminal_frame.height/ui->app.cell_height;
	int saved;
	if(terminal_app_start(&ui->app,columns?:1U,rows?:1U)<0)return -1;
	terminal_ui_sync(ui);
	if(!ui->app.client->activity){
		lv_obj_invalidate(ui->screen);
		lv_refr_now(lv_obj_get_display(ui->screen));
	}
	/* Layout is stable now; resize events from this first frame must not
	 * shorten the PTY grid before the window is shown. */
	ui->started=true;
	if(!ui->app.client->activity&&aux_lv_window_present_full(ui->window)<0)return -1;
	if (!ui->app.client->activity) {
		ui->presented = true;
		if (ui->app.client->mapping)
			ui->rendered_generation = ui->app.client->mapped_info.generation;
	}
	/* The manager shows the window with its frame; without one, it shows itself. */
	if(!ui->wm_socket[0]){
		if(gui_window_client_set_visible(ui->app.client,true,1)<0)return -1;
	}else if(gui_wm_client_show(ui->wm_socket,aux_lv_window_id(ui->window))<0){
		saved=errno;
		if(saved!=ENOENT&&saved!=ETIMEDOUT){errno=saved;return -1;}
		if(gui_window_client_set_visible(ui->app.client,true,1)<0)return -1;
	}
	aux_lv_window_set_refresh(ui->window,true);
	ui->ticked=terminal_now_ms();
	return 0;
}

/*
 * One wait for both descriptors: the program's output and the window's events
 * wake it, LVGL's next timer bounds the sleep, and the grid is brought up to
 * date before LVGL draws.
 */
int terminal_ui_step(terminal_ui*ui,int timeout_ms){
	terminal_app*app=&ui->app;
	struct pollfd fds[3];
	short pty_events=POLLIN;
	bool draw=!app->client->activity||window_activity_draws(app->client->activity);
	bool active=!app->client->activity||
		window_activity_accepts_input(app->client->activity);
	bool scrolling;
	uint64_t now;
	int ready;
	if(ui->error){errno=ui->error;return -1;}
	if(!app->running||!aux_lv_window_alive(ui->window))return 0;
	if(app->input_offset<app->input_length)pty_events|=POLLOUT;
	fds[0]=(struct pollfd){.fd=app->pty_fd,.events=pty_events};
	/*
	 * The bus brings the window's events with everything else, and what came
	 * there is dispatched here: the window's poll below does not wait. Events
	 * dispatched already wait in its queue, not on the bus.
	 */
	fds[1]=(struct pollfd){.fd=gui_bus_current(),.events=POLLIN};
	/* A signal or a callback that ran before this wait ends it. */
	fds[2]=(struct pollfd){.fd=gui_window_interrupt_fd(),.events=POLLIN};
	now = terminal_now_ms();
	scrolling = draw && active && terminal_ui_continuous(ui, now);
	if(gui_window_client_has_events(app->client))ui->again=true;
	if(ui->again)timeout_ms=0;
	if(draw&&active){
		uint32_t next=lv_timer_get_time_until_next();
		if((uint32_t)timeout_ms>next)timeout_ms=(int)next;
		if (terminal_ui_scrolling(ui) || (scrolling && app->client->frame_pending)) {
			int cap = app->client->frame_pending ? 24 : 16;

			if (timeout_ms < 0 || timeout_ms > cap)
				timeout_ms = cap;
		} else if (ui->accessibility_dirty) {
			int rem = ui->accessibility_due_ms > now ?
				  (int)(ui->accessibility_due_ms - now) : 0;

			if (timeout_ms < 0 || timeout_ms > rem)
				timeout_ms = rem;
		}
	}
	/* With nothing due, only what the window still owes bounds the wait. */
	if(timeout_ms<0)timeout_ms=aux_lv_window_wait_limit(ui->window,-1);
	timeout_ms=gui_bus_wait_limit(timeout_ms);
	ready=app->backend->poll(app->backend_opaque,fds,3,timeout_ms);
	if(ready<0)return errno==EINTR?1:-1;
	if(ready>0&&fds[2].revents)gui_window_interrupt_clear();
	if(fds[1].fd>=0&&fds[1].revents)(void)gui_bus_dispatch();
	if(ready>0&&terminal_app_service_pty(app,fds[0].revents)<0)return -1;
	if(app->client->activity){
		if(aux_lv_window_dispatch_input(ui->window)<0)return errno==ENODEV?0:-1;
		if(!aux_lv_window_alive(ui->window))return 0;
		active=window_activity_accepts_input(app->client->activity);
		draw=window_activity_draws(app->client->activity)&&app->client->mapping;
	}
	if(!draw){
		aux_lv_window_set_continuous_frame(ui->window, false);
		ui->again=false;
		if(ui->ime_visible)(void)gui_wm_client_ime_hide(ui->wm_socket,aux_lv_window_id(ui->window));
		ui->ime_visible=false;
		ui->ticked=terminal_now_ms();
		return app->running?1:0;
	}
	if(ui->prefs_due){
		ui->prefs_due=false;
		terminal_prefs_check(ui);
	}
	now = terminal_now_ms();
	scrolling = active && terminal_ui_continuous(ui, now);
	bool synced_frame = false;
	if (!(scrolling && app->client->frame_pending)) {
		if (active && terminal_app_touch_tick(app, now) < 0)
			return -1;
		synced_frame = app->dirty;
		terminal_ui_sync(ui);
	}
	/* Arm continuous pacing only when touch-scrolling or presenting a frame. */
	aux_lv_window_set_continuous_frame(
		ui->window,
		active && (terminal_ui_scrolling(ui) ||
			   (terminal_ui_continuous(ui, terminal_now_ms()) &&
			    (synced_frame || aux_lv_window_needs_present(ui->window))))
	);
	if (!terminal_ui_continuous(ui, terminal_now_ms()) &&
	    ui->accessibility_dirty &&
	    terminal_now_ms() >= ui->accessibility_due_ms)
		terminal_ui_flush_accessibility(ui);
	/* Render and present immediately on first map or resume. */
	if (app->client->mapping &&
	    (!ui->presented || app->client->mapped_info.generation != ui->rendered_generation)) {
		ui->drawn_valid = false;
		lv_obj_invalidate(ui->screen);
		lv_refr_now(lv_obj_get_display(ui->screen));
		if (aux_lv_window_present(ui->window) < 0)
			return errno == ENODEV ? 0 : -1;
		if (!aux_lv_window_needs_present(ui->window)) {
			ui->rendered_generation = app->client->mapped_info.generation;
			ui->presented = true;
			ui->drawn_top = app->history_sequence - app->view_offset;
			ui->drawn_pos_px =
				(int64_t)ui->drawn_top * (int64_t)app->cell_height -
				app->scroll_pixels;
			ui->drawn_scroll_pixels = app->scroll_pixels;
			ui->drawn_history_sequence = app->history_sequence;
			ui->drawn_cols = app->screen.columns;
			ui->drawn_rows = app->screen.rows;
			ui->drawn_cursor_visible = !app->view_offset && !app->search_active &&
						   app->screen.cursor_visible;
			ui->drawn_cursor_row = app->screen.cursor_row;
			ui->drawn_had_history = app->history_count != 0;
			ui->drawn_valid = ui->view_valid && !app->search_active &&
				!ui->serial_dialog &&
				!aux_m3_overlay_open(lv_obj_get_display(ui->screen));
			if (ui->drawn_valid)
				terminal_ui_snapshot_cells(ui);
		}
	}
	terminal_ui_sync_ime(ui);
	/* The shell may have exited with output still queued for the frame; draw and
	 * publish it before the loop returns and the window is torn down. */
	if(!app->running){
		terminal_ui_flush_accessibility(ui);
		lv_obj_invalidate(ui->screen);
		lv_refr_now(lv_obj_get_display(ui->screen));
		if(aux_lv_window_present(ui->window)<0)return -1;
	}
	/* A poll without a timeout counts no time for LVGL; the wait above is the loop's to add. */
	now=terminal_now_ms();
	if(active&&now>ui->ticked)
		aux_lv_tick((uint32_t)(now-ui->ticked));
	else if(!active)ui->ticked=now;
	ui->ticked=now;
	if(aux_lv_window_poll(ui->window,0)<0){
		/* Closing the window from its frame answers ENODEV until the destroyed event is read. */
		if(errno==ENODEV)return 0;
		return -1;
	}
	/* An accessibility activation queued above asks for the serial dialog now. */
	if(app->serial_request)terminal_ui_sync(ui);
	/* Input LVGL just delivered may have changed the grid; draw that before sleeping. */
	scrolling = active && terminal_ui_continuous(ui, terminal_now_ms());
	ui->again = app->dirty && !(scrolling && app->client->frame_pending);
	terminal_ui_sync_ime(ui);
	if(ui->error){errno=ui->error;return -1;}
	return app->running&&aux_lv_window_alive(ui->window)?1:0;
}

int terminal_ui_run(terminal_ui*ui){
	int prefs_watch=shell_prefs_watch(gui_bus(),terminal_prefs_saved,ui);
	lv_timer_t*prefs_timer=prefs_watch<0?lv_timer_create(terminal_prefs_tick,TERMINAL_PREFS_POLL_MS,ui):NULL;
	int result=1;
	while(!terminal_ui_stopping&&result>0){
		enum window_activity_state state=ui->app.client->activity;
		/* Without the interrupt fd a signal could slip in front of an endless wait. */
		result=terminal_ui_step(ui,(state&&!window_activity_draws(state))||
			gui_window_interrupt_fd()>=0?-1:(int)TERMINAL_IDLE_WAIT_MS);
	}
	if(prefs_timer)lv_timer_delete(prefs_timer);
	if(prefs_watch>=0)(void)ipcbus_close(prefs_watch);
	return result<0?-1:0;
}

int terminal_ui_close(terminal_ui*ui){
	int saved=0;
	if(ui->ime_visible)(void)gui_wm_client_ime_hide(ui->wm_socket,aux_lv_window_id(ui->window));
	ui->ime_visible=false;
	if(terminal_app_destroy(&ui->app)<0)saved=errno;
	free(ui->peek_row);
	ui->peek_row = NULL;
	ui->peek_columns = 0;
	ui->peek_valid = false;
	free(ui->prev_cells);
	ui->prev_cells = NULL;
	ui->prev_cell_count = 0;
	if(ui->window)aux_lv_window_destroy(ui->window);
	ui->window = NULL;
	free(ui->text_arena);
	ui->text_arena = NULL;
	ui->text_arena_cap = 0;
	ui->text_arena_used = 0;
	ui->view_valid = false;
	ui->started = false;
	ui->drawn_valid = false;
	if(saved){errno=saved;return -1;}
	return 0;
}

/* The host deletes its widgets when it builds them again; the program keeps running. */
static void terminal_ui_embed_deleted(lv_event_t*event){
	terminal_ui*ui=lv_event_get_user_data(event);
	if(lv_event_get_target(event)!=ui->view)return;
	(void)lv_display_remove_event_cb_with_user_data(
		lv_obj_get_display(ui->view),terminal_ui_refr_ready,ui
	);
	ui->view=ui->reader=ui->title=NULL;
	ui->search=ui->search_field=ui->search_text=ui->search_caret=ui->search_status=NULL;
	memset(ui->search_buttons,0,sizeof(ui->search_buttons));
	ui->view_valid=false,ui->drawn_valid=false;
	ui->handle_count=0;
}

/* Find floats over the top right of the grid, wherever the host's column puts it. */
static void terminal_ui_embed_place_search(terminal_ui*ui){
	if(!ui->search)return;
	lv_obj_align(
		ui->search,LV_ALIGN_TOP_RIGHT,-aux_m3_dp(16),lv_obj_get_y(ui->view)+aux_m3_dp(12)
	);
}

static void terminal_ui_embed_resized(lv_event_t*event){
	terminal_ui*ui=lv_event_get_user_data(event);
	terminal_ui_regrid(ui);
	terminal_ui_embed_place_search(ui);
}

unsigned terminal_ui_embed_output(const terminal_ui*ui){
	return ui->window?aux_lv_window_client(ui->window)->caps.output_index:0U;
}

lv_obj_t*terminal_ui_embed(terminal_ui*ui,lv_obj_t*parent){
	lv_display_t*display;
	if(!ui||!parent){errno=EINVAL;return NULL;}
	if(ui->view)lv_obj_delete(ui->view);
	display=lv_obj_get_display(parent);
	if(!(ui->window=aux_lv_window_for_display(display))){errno=ENODEV;return NULL;}
	ui->embedded=true,ui->presented=true,ui->drawn_valid=false;
	ui->screen=lv_obj_get_screen(parent);
	if(!(ui->view=lv_obj_create(parent)))return NULL;
	lv_obj_remove_style_all(ui->view);
	lv_obj_set_width(ui->view,LV_PCT(100));
	lv_obj_set_flex_grow(ui->view,1);
	lv_obj_set_style_bg_opa(ui->view,LV_OPA_COVER,0);
	lv_obj_remove_flag(ui->view,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(ui->view,LV_OBJ_FLAG_CLICKABLE);
	ui->reader=lv_label_create(ui->view);
	lv_obj_set_size(ui->reader,LV_PCT(100),LV_PCT(100));
	lv_label_set_long_mode(ui->reader,LV_LABEL_LONG_CLIP);
	lv_obj_set_style_text_opa(ui->reader,LV_OPA_TRANSP,0);
	lv_label_set_text(ui->reader,"");
	(void)aux_lv_set_accessible_name(ui->view,_("Terminal output"));
	(void)aux_lv_set_accessible_role(ui->view,GUI_ACCESSIBILITY_ROLE_TERMINAL);
	lv_obj_add_event_cb(ui->view,terminal_view_draw,LV_EVENT_DRAW_MAIN,ui);
	lv_obj_add_event_cb(ui->view,terminal_ui_embed_resized,LV_EVENT_SIZE_CHANGED,ui);
	lv_obj_add_event_cb(ui->view,terminal_ui_embed_deleted,LV_EVENT_DELETE,ui);
	lv_display_add_event_cb(display,terminal_ui_refr_ready,LV_EVENT_REFR_READY,ui);
	/* Its window manager is that of the display the application was opened on. */
	if(gui_wm_client_path(terminal_ui_embed_output(ui),ui->wm_socket,sizeof(ui->wm_socket))<0)
		ui->wm_socket[0]=0;
	return ui->view;
}

void terminal_ui_embed_chrome(
	terminal_ui*ui,lv_obj_t*title,lv_obj_t*const search[5],lv_obj_t*const buttons[3]
){
	static const lv_event_cb_t actions[3]={terminal_search_previous,terminal_search_next,terminal_search_close};
	ui->title=title;
	for(unsigned index=0;index<5U;index++)if(!search[index])return;
	for(unsigned index=0;index<3U;index++)if(!buttons[index])return;
	ui->search=search[0],ui->search_field=search[1],ui->search_text=search[2];
	ui->search_caret=search[3],ui->search_status=search[4];
	lv_obj_add_flag(ui->search,LV_OBJ_FLAG_IGNORE_LAYOUT);
	lv_obj_add_flag(ui->search,LV_OBJ_FLAG_HIDDEN);
	for(unsigned index=0;index<3U;index++){
		ui->search_buttons[index]=buttons[index];
		lv_obj_add_event_cb(buttons[index],actions[index],LV_EVENT_CLICKED,ui);
	}
	terminal_ui_style(ui);
	lv_obj_update_layout(ui->screen);
	terminal_ui_embed_place_search(ui);
}

void terminal_ui_embed_model(terminal_ui*ui){
	ui->app.client=aux_lv_window_client(ui->window);
	ui->app.window_alive=true;
	ui->pad=(int32_t)shell_prefs_px(TERMINAL_PAD);
	ui->font_px=ui->font_px?:TERMINAL_FONT_PX;
	ui->font=aux_lv_font_mono_px(ui->font_px);
	ui->app.cell_width=(uint32_t)lv_font_get_glyph_width(ui->font,'M',0)?:1U;
	ui->app.cell_height=(uint32_t)lv_font_get_line_height(ui->font)?:1U;
	terminal_ui_style(ui);
	terminal_ui_apply_scheme(ui);
}

int terminal_ui_embed_start(terminal_ui*ui,bool fit){
	terminal_app*app=&ui->app;
	size_t columns,rows;
	int32_t width,height;
	if(!ui->view){errno=ENODEV;return -1;}
	lv_obj_update_layout(ui->screen);
	/* Where the grid is, for the pointer; nothing is resized before the start. */
	terminal_ui_regrid(ui);
	width=lv_obj_get_width(ui->view)-ui->pad*2,height=lv_obj_get_height(ui->view)-ui->pad*2;
	columns=width>0?(size_t)width/app->cell_width:0,rows=height>0?(size_t)height/app->cell_height:0;
	if(!columns)columns=TERMINAL_DEFAULT_COLUMNS;
	if(!rows)rows=TERMINAL_DEFAULT_ROWS;
	if(columns>TERMINAL_MAX_COLUMNS)columns=TERMINAL_MAX_COLUMNS;
	if(rows>TERMINAL_MAX_ROWS)rows=TERMINAL_MAX_ROWS;
	if(fit)app->requested_columns=columns,app->requested_rows=rows;
	if(terminal_app_start(app,columns,rows)<0)return -1;
	ui->started=true,ui->drawn_valid=false;
	app->dirty=true;
	return 0;
}

bool terminal_ui_embed_input(terminal_ui*ui,const struct window_event*event){
	bool taken=false;
	if(!ui->view||!ui->started)return false;
	switch(event->type){
	case WINDOW_EVENT_POINTER_ENTER:case WINDOW_EVENT_POINTER_LEAVE:case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:case WINDOW_EVENT_POINTER_AXIS:case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_MOTION:case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(event->flags&WINDOW_EVENT_OVERFLOW)terminal_app_input_lost(&ui->app);
		taken=terminal_ui_pointer(ui,event);
		/* The widgets see every end of a press, their own or not. */
		if(event->type==WINDOW_EVENT_POINTER_LEAVE||event->type==WINDOW_EVENT_POINTER_CANCEL||
		   event->type==WINDOW_EVENT_TOUCH_CANCEL)return false;
		return taken;
	case WINDOW_EVENT_KEYBOARD_KEY:
		/* Back is the host's to route; see terminal_ui_embed_back. */
		if(event->input.input_type==EV_KEY&&event->input.input_code==KEY_BACK)return false;
		taken=true;
		break;
	default:break;
	}
	if(terminal_app_handle_event(&ui->app,event)<0)terminal_ui_fail(ui);
	return taken;
}

int terminal_ui_embed_sync(terminal_ui*ui){
	uint64_t now=terminal_now_ms();
	if(!ui->view||!ui->started)return 0;
	if(terminal_app_touch_tick(&ui->app,now)<0)terminal_ui_fail(ui);
	terminal_ui_sync(ui);
	if(ui->accessibility_dirty&&now>=ui->accessibility_due_ms)terminal_ui_flush_accessibility(ui);
	terminal_ui_sync_ime(ui);
	if(ui->error){
		errno=ui->error;
		ui->error=0;
		return -1;
	}
	return terminal_ui_scrolling(ui)||ui->app.touch_time||ui->accessibility_dirty;
}

void terminal_ui_embed_zoom(terminal_ui*ui,int delta){
	int px=(int)(ui->font_px?:TERMINAL_FONT_PX)+delta;
	if(ui->view)terminal_ui_set_font_px(ui,px>0?(uint32_t)px:1U);
}

/* The shell puts its own keyboard away on Back before the application hears of it. */
bool terminal_ui_embed_back(terminal_ui*ui){
	if(ui->app.search_active){
		terminal_app_search_close(&ui->app);
		return true;
	}
	return false;
}

void terminal_ui_embed_hide(terminal_ui*ui){
	if(ui->app.initialized&&ui->app.tsm)terminal_app_input_lost(&ui->app);
	ui->pointer_captured=false,ui->pinch_active=false,ui->tap_candidate=false;
	if(ui->ime_visible&&ui->wm_socket[0])
		(void)gui_wm_client_ime_hide(ui->wm_socket,aux_lv_window_id(ui->window));
	ui->ime_visible=false;
	ui->presented=false;
}

void terminal_ui_embed_show(terminal_ui*ui){
	ui->presented=true,ui->drawn_valid=false;
	ui->app.dirty=true;
}

void terminal_ui_embed_release(terminal_ui*ui){
	if(ui->view)lv_obj_delete(ui->view);
	free(ui->peek_row),free(ui->prev_cells),free(ui->text_arena);
	ui->peek_row=NULL,ui->prev_cells=NULL,ui->text_arena=NULL;
	ui->peek_columns=0,ui->prev_cell_count=0,ui->text_arena_cap=0,ui->text_arena_used=0;
}

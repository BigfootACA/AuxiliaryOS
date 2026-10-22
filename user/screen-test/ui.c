/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"screen-test-private.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-material.h>
#include<linux/input-event-codes.h>
#include<string.h>

/* Grid lines and checker squares this far apart, in dp. */
#define SCREEN_TEST_GRID_DP 32
#define SCREEN_TEST_CHECKER_DP 8

const char*screen_test_pattern_name(screen_test_pattern pattern){
	static const char*const names[SCREEN_TEST_PATTERN_COUNT]={
		"Red","Green","Blue","White","Black","Gray","Gradient","Color bars","Grid","Checkerboard",
	};
	return pattern<SCREEN_TEST_PATTERN_COUNT?names[pattern]:"";
}

static void screen_test_fill(lv_layer_t*layer,int32_t x1,int32_t y1,int32_t x2,int32_t y2,lv_color_t color){
	lv_draw_rect_dsc_t rect;
	lv_area_t area={x1,y1,x2,y2};
	lv_draw_rect_dsc_init(&rect);
	rect.bg_color=color;
	rect.bg_opa=LV_OPA_COVER;
	lv_draw_rect(layer,&rect,&area);
}

static void screen_test_draw(lv_event_t*event){
	static const uint32_t bars[8]={0xffffff,0xffff00,0x00ffff,0x00ff00,0xff00ff,0xff0000,0x0000ff,0x000000};
	screen_test_ui*ui=lv_event_get_user_data(event);
	lv_layer_t*layer=lv_event_get_layer(event);
	lv_area_t area;
	int32_t width,height;
	lv_obj_get_coords(ui->area,&area);
	width=lv_area_get_width(&area),height=lv_area_get_height(&area);
	switch(ui->pattern){
	case SCREEN_TEST_RED:screen_test_fill(layer,area.x1,area.y1,area.x2,area.y2,lv_color_hex(0xff0000));break;
	case SCREEN_TEST_GREEN:screen_test_fill(layer,area.x1,area.y1,area.x2,area.y2,lv_color_hex(0x00ff00));break;
	case SCREEN_TEST_BLUE:screen_test_fill(layer,area.x1,area.y1,area.x2,area.y2,lv_color_hex(0x0000ff));break;
	case SCREEN_TEST_WHITE:screen_test_fill(layer,area.x1,area.y1,area.x2,area.y2,lv_color_white());break;
	case SCREEN_TEST_BLACK:screen_test_fill(layer,area.x1,area.y1,area.x2,area.y2,lv_color_black());break;
	case SCREEN_TEST_GRAY:screen_test_fill(layer,area.x1,area.y1,area.x2,area.y2,lv_color_hex(0x808080));break;
	case SCREEN_TEST_GRADIENT:{
		lv_draw_rect_dsc_t rect;
		lv_draw_rect_dsc_init(&rect);
		rect.bg_opa=LV_OPA_COVER;
		rect.bg_grad.dir=LV_GRAD_DIR_HOR;
		rect.bg_grad.stops_count=2;
		rect.bg_grad.stops[0].color=lv_color_black(),rect.bg_grad.stops[0].opa=LV_OPA_COVER,rect.bg_grad.stops[0].frac=0;
		rect.bg_grad.stops[1].color=lv_color_white(),rect.bg_grad.stops[1].opa=LV_OPA_COVER,rect.bg_grad.stops[1].frac=255;
		lv_draw_rect(layer,&rect,&area);
		break;
	}
	case SCREEN_TEST_BARS:
		for(int32_t bar=0;bar<8;bar++)screen_test_fill(
			layer,area.x1+width*bar/8,area.y1,area.x1+width*(bar+1)/8-1,area.y2,lv_color_hex(bars[bar])
		);
		break;
	case SCREEN_TEST_GRID:{
		int32_t step=aux_m3_dp(SCREEN_TEST_GRID_DP)?:1;
		screen_test_fill(layer,area.x1,area.y1,area.x2,area.y2,lv_color_black());
		for(int32_t x=0;x<width;x+=step)screen_test_fill(layer,area.x1+x,area.y1,area.x1+x,area.y2,lv_color_white());
		for(int32_t y=0;y<height;y+=step)screen_test_fill(layer,area.x1,area.y1+y,area.x2,area.y1+y,lv_color_white());
		/* The last row and column of pixels, so every edge of the panel shows. */
		screen_test_fill(layer,area.x2,area.y1,area.x2,area.y2,lv_color_white());
		screen_test_fill(layer,area.x1,area.y2,area.x2,area.y2,lv_color_white());
		break;
	}
	case SCREEN_TEST_CHECKER:{
		int32_t step=aux_m3_dp(SCREEN_TEST_CHECKER_DP)?:1;
		screen_test_fill(layer,area.x1,area.y1,area.x2,area.y2,lv_color_black());
		for(int32_t y=0;y<height;y+=step)for(int32_t x=(y/step)%2*step;x<width;x+=step*2)
			screen_test_fill(layer,area.x1+x,area.y1+y,area.x1+x+step-1,area.y1+y+step-1,lv_color_white());
		break;
	}
	default:break;
	}
}

void screen_test_ui_init(screen_test_ui*ui){
	memset(ui,0,sizeof(*ui));
}

bool screen_test_ui_step(screen_test_ui*ui,int direction){
	int next=(int)ui->pattern+direction;
	if(next<0)next=0;
	if(next>=SCREEN_TEST_PATTERN_COUNT)return false;
	ui->pattern=(screen_test_pattern)next;
	/* The way on is said once, over the first pattern only. */
	if(ui->hint&&ui->pattern)lv_obj_add_flag(ui->hint,LV_OBJ_FLAG_HIDDEN);
	if(ui->area)lv_obj_invalidate(ui->area);
	return true;
}

void screen_test_ui_build(lv_obj_t*screen,void*opaque){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	screen_test_ui*ui=opaque;
	ui->screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	ui->area=lv_obj_create(screen);
	lv_obj_remove_style_all(ui->area);
	lv_obj_set_size(ui->area,LV_PCT(100),LV_PCT(100));
	lv_obj_remove_flag(ui->area,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(ui->area,screen_test_draw,LV_EVENT_DRAW_MAIN,ui);
	ui->hint=aux_m3_text(screen,AUX_M3_TEXT_BODY,gui_i18n_tr("Tap or press a key for the next pattern; Esc leaves"));
	lv_obj_set_style_bg_color(ui->hint,scheme->inverse_surface,0);
	lv_obj_set_style_text_color(ui->hint,scheme->inverse_on_surface,0);
	lv_obj_set_style_bg_opa(ui->hint,LV_OPA_COVER,0);
	lv_obj_set_style_radius(ui->hint,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_pad_hor(ui->hint,aux_m3_dp(20),0);
	lv_obj_set_style_pad_ver(ui->hint,aux_m3_dp(12),0);
	lv_obj_align(ui->hint,LV_ALIGN_BOTTOM_MID,0,-aux_m3_dp(32));
	if(ui->pattern)lv_obj_add_flag(ui->hint,LV_OBJ_FLAG_HIDDEN);
}

/* A tap, a click or the keys move through the patterns; past the last, or with Esc, the test ends. */
int screen_test_ui_event(const struct window_event*event,void*opaque){
	screen_test_ui*ui=opaque;
	const struct window_event_input*input;
	int direction=0;
	if(!event)return AUX_LV_APP_EVENT_NONE;
	input=&event->input;
	switch(event->type){
	case WINDOW_EVENT_TOUCH_UP:direction=1;break;
	case WINDOW_EVENT_POINTER_BUTTON:
		if(input->input_code==BTN_LEFT&&!input->input_value)direction=1;
		else if(input->input_code==BTN_RIGHT&&!input->input_value)direction=-1;
		break;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(input->input_type!=EV_KEY||input->input_value!=1)break;
		switch(input->input_code){
		case KEY_ESC:return AUX_LV_APP_EVENT_QUIT;
		case KEY_LEFT:case KEY_UP:case KEY_PAGEUP:case KEY_BACKSPACE:direction=-1;break;
		case KEY_RIGHT:case KEY_DOWN:case KEY_PAGEDOWN:case KEY_SPACE:case KEY_ENTER:direction=1;break;
		default:break;
		}
		break;
	default:break;
	}
	if(direction&&!screen_test_ui_step(ui,direction))return AUX_LV_APP_EVENT_QUIT;
	return AUX_LV_APP_EVENT_NONE;
}

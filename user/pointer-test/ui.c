/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"pointer-test-private.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define POINTER_TEST_STROKE_DP 3

static void pointer_test_status_update(pointer_test_ui*ui){
	char text[POINTER_TEST_TEXT_MAX];
	if(!ui->status)return;
	pointer_test_status(&ui->model,text,sizeof(text));
	lv_label_set_text(ui->status,text);
}

static void pointer_test_dirty(
	pointer_test_ui*ui,int32_t x1,int32_t y1,int32_t x2,int32_t y2,int32_t margin
){
	lv_area_t bounds,area;
	int64_t left=(int64_t)LV_MIN(x1,x2)-margin,top=(int64_t)LV_MIN(y1,y2)-margin;
	int64_t right=(int64_t)LV_MAX(x1,x2)+margin,bottom=(int64_t)LV_MAX(y1,y2)+margin;
	if(!ui->area)return;
	left=LV_MAX(left,0),top=LV_MAX(top,0);
	right=LV_MIN(right,lv_obj_get_width(ui->area)-1);
	bottom=LV_MIN(bottom,lv_obj_get_height(ui->area)-1);
	if(left>right||top>bottom)return;
	lv_obj_get_coords(ui->area,&bounds);
	area=(lv_area_t){bounds.x1+(int32_t)left,bounds.y1+(int32_t)top,
		bounds.x1+(int32_t)right,bounds.y1+(int32_t)bottom};
	lv_obj_invalidate_area(ui->area,&area);
}

static void pointer_test_canvas_ensure(pointer_test_ui*ui){
	lv_draw_buf_t*buffer,*old=ui->trail;
	int32_t width,height;
	if(!ui->area)return;
	width=lv_obj_get_width(ui->area),height=lv_obj_get_height(ui->area);
	if(width<1||height<1||(old&&old->header.w==(uint32_t)width&&
		old->header.h==(uint32_t)height))return;
	if((uint64_t)width*height>UINT32_MAX/4U||
		!(buffer=lv_draw_buf_create((uint32_t)width,(uint32_t)height,
			LV_COLOR_FORMAT_ARGB8888,LV_STRIDE_AUTO))){
		fputs("pointer-test: trail buffer allocation failed\n",stderr);
		return;
	}
	lv_draw_buf_clear(buffer,NULL);
	if(old){
		lv_area_t common={0,0,(int32_t)LV_MIN(old->header.w,(uint32_t)width)-1,
			(int32_t)LV_MIN(old->header.h,(uint32_t)height)-1};
		lv_draw_buf_copy(buffer,&common,old,&common);
	}
	ui->trail=buffer;
	lv_canvas_set_draw_buf(ui->area,buffer);
	if(old)lv_draw_buf_destroy(old);
}

static void pointer_test_canvas_size(lv_event_t*event){
	pointer_test_ui*ui=lv_event_get_user_data(event);
	if(lv_event_get_code(event)==LV_EVENT_DELETE){ui->area=NULL;return;}
	pointer_test_canvas_ensure(ui);
}

static void pointer_test_segment(
	pointer_test_ui*ui,int32_t x1,int32_t y1,int32_t x2,int32_t y2,bool down
){
	lv_draw_line_dsc_t line;
	lv_layer_t layer;
	lv_display_t*display;
	bool invalidation;
	if(!ui->trail||!ui->area)return;
	lv_canvas_init_layer(ui->area,&layer);
	lv_draw_line_dsc_init(&line);
	line.width=aux_m3_dp(POINTER_TEST_STROKE_DP)?:1;
	line.round_start=line.round_end=1;
	line.color=lv_palette_main(down?LV_PALETTE_RED:LV_PALETTE_BLUE);
	line.p1=(lv_point_precise_t){x1,y1};
	line.p2=(lv_point_precise_t){x2,y2};
	lv_draw_line(&layer,&line);
	display=lv_obj_get_display(ui->area);
	invalidation=lv_display_is_invalidation_enabled(display);
	lv_display_enable_invalidation(display,false);
	lv_canvas_finish_layer(ui->area,&layer);
	lv_display_enable_invalidation(display,invalidation);
	pointer_test_dirty(ui,x1,y1,x2,y2,line.width/2+2);
}

static void pointer_test_add(
	pointer_test_ui*ui,int32_t x,int32_t y,bool down,bool start
){
	const pointer_test_point*previous;
	if(!start&&ui->model.count&&
	   (previous=pointer_test_trail_at(&ui->model,ui->model.count-1U)))
		pointer_test_segment(ui,previous->x,previous->y,x,y,down);
	pointer_test_trail_add(&ui->model,x,y,down);
	pointer_test_status_update(ui);
}

void pointer_test_ui_clear(pointer_test_ui*ui){
	if(!ui)return;
	pointer_test_trail_reset(&ui->model);
	if(ui->trail)lv_draw_buf_clear(ui->trail,NULL);
	if(ui->area)lv_obj_invalidate(ui->area);
	pointer_test_status_update(ui);
}

static void pointer_test_clear_clicked(lv_event_t*event){
	pointer_test_ui_clear(lv_event_get_user_data(event));
}

static void pointer_test_close_clicked(lv_event_t*event){
	(void)event;
	aux_lv_app_request_quit();
}

void pointer_test_ui_init(pointer_test_ui*ui){
	memset(ui,0,sizeof(*ui));
	pointer_test_trail_init(&ui->model);
}

void pointer_test_ui_destroy(pointer_test_ui*ui){
	if(!ui)return;
	if(ui->trail)lv_draw_buf_destroy(ui->trail);
	ui->trail=NULL;
}

void pointer_test_ui_build(lv_obj_t*screen,void*opaque){
	pointer_test_ui*ui=opaque;
	lv_obj_t*footer,*button,*note;
	ui->screen=screen;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	ui->area=lv_canvas_create(screen);
	lv_obj_set_pos(ui->area,0,0);
	lv_obj_set_size(ui->area,LV_PCT(100),LV_PCT(100));
	lv_obj_add_event_cb(ui->area,pointer_test_canvas_size,
		LV_EVENT_SIZE_CHANGED,ui);
	lv_obj_add_event_cb(ui->area,pointer_test_canvas_size,LV_EVENT_DELETE,ui);
	ui->status=aux_m3_text(screen,AUX_M3_TEXT_LABEL,"");
	lv_obj_set_pos(ui->status,aux_m3_dp(16),aux_m3_dp(16));
	lv_obj_set_style_bg_color(ui->status,aux_m3_scheme_current()->surface_container,0);
	lv_obj_set_style_bg_opa(ui->status,LV_OPA_90,0);
	lv_obj_set_style_radius(ui->status,aux_m3_dp(8),0);
	lv_obj_set_style_pad_hor(ui->status,aux_m3_dp(12),0);
	lv_obj_set_style_pad_ver(ui->status,aux_m3_dp(8),0);
	note=aux_m3_text(screen,AUX_M3_TEXT_BODY_SMALL,_(pointer_test_identity_note()));
	aux_m3_text_set_variant(note);
	lv_obj_set_width(note,LV_PCT(85));
	lv_obj_align(note,LV_ALIGN_TOP_LEFT,aux_m3_dp(16),aux_m3_dp(68));
	lv_obj_set_style_bg_color(note,aux_m3_scheme_current()->surface_container,0);
	lv_obj_set_style_bg_opa(note,LV_OPA_80,0);
	lv_obj_set_style_radius(note,aux_m3_dp(8),0);
	lv_obj_set_style_pad_hor(note,aux_m3_dp(12),0);
	lv_obj_set_style_pad_ver(note,aux_m3_dp(6),0);
	footer=lv_obj_create(screen);
	lv_obj_remove_style_all(footer);
	lv_obj_set_size(footer,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
	lv_obj_set_style_pad_column(footer,aux_m3_dp(8),0);
	lv_obj_set_flex_flow(footer,LV_FLEX_FLOW_ROW);
	lv_obj_align(footer,LV_ALIGN_BOTTOM_RIGHT,-aux_m3_dp(16),-aux_m3_dp(16));
	button=aux_m3_button(footer,AUX_M3_BUTTON_TEXT,_("Clear"),NULL);
	lv_obj_add_event_cb(button,pointer_test_clear_clicked,LV_EVENT_CLICKED,ui);
	button=aux_m3_button(footer,AUX_M3_BUTTON_FILLED,_("Close"),NULL);
	lv_obj_add_event_cb(button,pointer_test_close_clicked,LV_EVENT_CLICKED,ui);
	lv_obj_update_layout(screen);
	pointer_test_canvas_ensure(ui);
	pointer_test_status_update(ui);
}

int pointer_test_ui_event(const struct window_event*event,void*opaque){
	pointer_test_ui*ui=opaque;
	const struct window_event_input*input;
	bool changed;
	if(!event||!ui)return AUX_LV_APP_EVENT_NONE;
	input=&event->input;
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		if(ui->model.down)pointer_test_trail_add(
			&ui->model,ui->model.x,ui->model.y,false
		);
		pointer_test_status_update(ui);
		return AUX_LV_APP_EVENT_NONE;
	}
	changed=false;
	if(event->type>=WINDOW_EVENT_POINTER_ENTER&&
	   event->type<=WINDOW_EVENT_TOUCH_CANCEL){
		changed=pointer_test_trail_source(&ui->model,
			(event->flags&WINDOW_EVENT_HAS_SOURCE)!=0,input->source_kind,
			input->source_bustype,input->source_vendor,input->source_product,
			input->source_version);
		if(changed)ui->model.down=false;
	}
	switch(event->type){
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(input->input_type!=EV_KEY||input->input_value!=1)
			return AUX_LV_APP_EVENT_NONE;
		if(input->input_code==KEY_ESC)return AUX_LV_APP_EVENT_QUIT;
		if(input->input_code==KEY_C||input->input_code==KEY_DELETE)
			pointer_test_ui_clear(ui);
		return AUX_LV_APP_EVENT_NONE;
	case WINDOW_EVENT_POINTER_BUTTON:
		pointer_test_add(ui,(int32_t)input->local_x,(int32_t)input->local_y,
			input->input_value!=0,changed);
		break;
	case WINDOW_EVENT_POINTER_MOTION:
		pointer_test_add(ui,(int32_t)input->local_x,(int32_t)input->local_y,
			ui->model.down,changed);
		break;
	case WINDOW_EVENT_POINTER_CANCEL:
		pointer_test_add(ui,(int32_t)input->local_x,(int32_t)input->local_y,
			false,changed);
		break;
	case WINDOW_EVENT_TOUCH_DOWN:
		if(input->slot)return AUX_LV_APP_EVENT_NONE;
		pointer_test_add(ui,(int32_t)input->local_x,(int32_t)input->local_y,
			true,changed);
		break;
	case WINDOW_EVENT_TOUCH_MOTION:
		if(input->slot||!ui->model.down)return AUX_LV_APP_EVENT_NONE;
		pointer_test_add(ui,(int32_t)input->local_x,(int32_t)input->local_y,
			true,false);
		break;
	case WINDOW_EVENT_TOUCH_UP:case WINDOW_EVENT_TOUCH_CANCEL:
		if(input->slot||!ui->model.down)return AUX_LV_APP_EVENT_NONE;
		pointer_test_add(ui,(int32_t)input->local_x,(int32_t)input->local_y,
			false,false);
		break;
	default:return AUX_LV_APP_EVENT_NONE;
	}
	return AUX_LV_APP_EVENT_NONE;
}

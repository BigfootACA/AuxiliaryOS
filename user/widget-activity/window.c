/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"widget.h"
#include<gui/lvgl-material.h>
#include<gui/lvgl-fonts.h>
#include<linux/input-event-codes.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

/* Events schedule a response; the poll loop owns window destruction. */
static void action(lv_event_t*event){
	widget_service*s=lv_event_get_user_data(event);
	if(!s->response)s->response=(intptr_t)lv_obj_get_user_data(lv_event_get_target(event));
}

static void key(void*opaque,aux_lv_window*window,const struct window_event*event){
	widget_service*s=opaque;
	(void)window;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT)s->response=0;
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.input_value&&
		(event->input.input_code==KEY_ESC||event->input.input_code==KEY_BACK))s->response=-ECANCELED;
}

static lv_obj_t*button(widget_service*s,lv_obj_t*panel,const char*label,int response){
	lv_obj_t*b=aux_m3_button(panel,AUX_M3_BUTTON_FILLED,NULL,label);
	lv_obj_set_user_data(b,(void*)(intptr_t)response);
	lv_obj_add_event_cb(b,action,LV_EVENT_CLICKED,s);
	return b;
}

int widget_show(widget_service*s){
	widget_request*r=s->queue[0];
	struct aux_lv_window_create options={
		.decorated=true,.title=s->kind==GUI_WIDGET_FILE?"File chooser":
			s->kind==GUI_WIDGET_MESSAGE?"Application message":"Application input",
		.width=400,.height=320,.ops=s->ops,.ops_opaque=s->opaque,.event_observer=key,.event_opaque=s,
	};
	char sender[64];
	if(!(s->window=aux_lv_window_create(&options)))return -1;
	aux_lv_window_become_default(s->window);
	lv_obj_t*panel=aux_lv_window_screen(s->window),*first=NULL;
	aux_lv_fonts_apply(lv_obj_get_display(panel));
	lv_obj_set_flex_flow(panel,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(panel,aux_m3_dp(12),0);
	snprintf(sender,sizeof(sender),"Application (uid %u)",r->uid);
	aux_m3_text(panel,AUX_M3_TEXT_LABEL,sender);
	lv_obj_set_width(aux_m3_text(panel,AUX_M3_TEXT_TITLE,r->title),LV_PCT(100));
	if(r->message[0])lv_obj_set_width(aux_m3_text(panel,AUX_M3_TEXT_BODY,r->message),LV_PCT(100));
	if(s->kind==GUI_WIDGET_INPUT){
		s->input=lv_textarea_create(panel);
		lv_textarea_set_one_line(s->input,true);
		lv_textarea_set_max_length(s->input,GUI_WIDGET_TEXT_MAX);
		lv_textarea_set_text(s->input,r->initial);
		lv_obj_set_width(s->input,LV_PCT(100));
		lv_obj_set_user_data(s->input,(void*)(intptr_t)1);
		lv_obj_add_event_cb(s->input,action,LV_EVENT_READY,s);
		first=s->input;
	}
	for(size_t i=0;i<r->count;i++){
		widget_option*o=&r->options[i];
		if(r->multiple){
			o->control=lv_checkbox_create(panel);
			lv_checkbox_set_text(o->control,o->label);
		}else o->control=button(s,panel,o->label,(int)i+1);
		if(!first)first=o->control;
	}
	if(s->kind==GUI_WIDGET_INPUT||r->multiple)button(s,panel,r->accept,1);
	if(r->cancel[0]){
		lv_obj_t*cancel=button(s,panel,r->cancel,-ECANCELED);
		if(!first)first=cancel;
	}
	if(first)lv_group_focus_obj(first);
	return aux_lv_window_present(s->window);
}

void widget_hide(widget_service*s){
	if(s->window)aux_lv_window_destroy(s->window);
	s->window=NULL;s->input=NULL;s->response=0;
}

int widget_answer(widget_service*s,ipcbus_writer*w,unsigned choice){
	widget_request*r=s->queue[0];
	gui_window_info info;
	if(!s->window||gui_window_client_get_info(aux_lv_window_client(s->window),&info)<0||
		!(info.flags&WINDOW_CREATE_VISIBLE)||!info.opacity||!info.focused)return -EAGAIN;
	ipcbus_write_map_begin(w);
	if(s->kind==GUI_WIDGET_INPUT){
		const char*text=lv_textarea_get_text(s->input);
		if(strlen(text)>GUI_WIDGET_TEXT_MAX)return -E2BIG;
		if(strpbrk(text,"\r\n"))return -EINVAL;
		ipcbus_write_key(w,"text");ipcbus_write_string(w,text);
	}else if(s->kind==GUI_WIDGET_MESSAGE){
		if(!choice||choice>r->count)return -EINVAL;
		ipcbus_write_key(w,"choice");ipcbus_write_string(w,r->options[choice-1].id);
	}else{
		size_t count=0;
		ipcbus_write_key(w,"files");ipcbus_write_array_begin(w);
		for(size_t i=0;i<r->count;i++){
			widget_option*o=&r->options[i];
			if(r->multiple?!lv_obj_has_state(o->control,LV_STATE_CHECKED):i+1!=choice)continue;
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"displayName");ipcbus_write_string(w,o->label);
			ipcbus_write_key(w,"fd");ipcbus_write_fd(w,o->fd);
			ipcbus_write_map_end(w);count++;
		}
		if(!count)return -EAGAIN;
		ipcbus_write_array_end(w);
	}
	ipcbus_write_map_end(w);
	return -w->error;
}

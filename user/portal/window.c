/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"portal.h"
#include"../desktop-shell/icons.h"
#include<gui/lvgl-material.h>
#include<gui/lvgl-fonts.h>
#include<gui/theme-pack.h>
#include<gui/wm-client.h>
#include<linux/input-event-codes.h>
#include<stdio.h>

static void choose(lv_event_t*event){
	portal*s=lv_event_get_user_data(event);
	s->choice=(uintptr_t)lv_obj_get_user_data(lv_event_get_target(event));
	s->remember_choice=s->remember&&lv_obj_has_state(s->remember,LV_STATE_CHECKED);
	s->answer=true;
}

static void observe(void*opaque,aux_lv_window*window,const struct window_event*event){
	portal*s=opaque;
	(void)window;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT)s->raise=true;
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.input_code==KEY_ESC&&event->input.input_value){
		s->choice=0;s->remember_choice=false;s->answer=true;
	}
}

int portal_ui_show(portal*s){
	if(s->count&&s->items[0].file_chooser)return portal_chooser_show(s);
	gui_window_client probe;
	gui_window_caps caps;
	gui_window_client_init(&probe);
	if(s->ops&&gui_window_client_set_ops(&probe,s->ops,s->ops_opaque)<0)return -1;
	if(gui_window_client_open(&probe,0)<0)return -1;
	int result=gui_window_client_get_caps(&probe,&caps);
	(void)gui_window_client_close(&probe);
	if(result<0)return -1;
	struct aux_lv_window_create options={
		.title="System request",.width=caps.width,.height=caps.height,
		.fullscreen=true,.transparent=true,.ops=s->ops,.ops_opaque=s->ops_opaque,
		.start_hidden=!s->ops,
		.event_observer=observe,.event_opaque=s,
	};
	shell_prefs prefs;
	aux_theme_pack*pack;
	lv_obj_t*screen,*card,*label,*row,*first=NULL;
	portal_item*item=&s->items[0];
	char identity[160];
	const lv_image_dsc_t*icon;
	if(!(s->window=aux_lv_window_create(&options)))return -1;
	aux_lv_window_become_default(s->window);
	screen=aux_lv_window_screen(s->window);
	shell_prefs_init(&prefs);(void)shell_prefs_load(&prefs,NULL);
	pack=aux_theme_pack_load(prefs.theme_pack);
	if(!pack)pack=aux_theme_pack_load(shell_prefs_theme_pack_default(prefs.theme));
	if(pack)aux_m3_theme_init_pack(lv_obj_get_display(screen),pack);
	else aux_m3_theme_init(lv_obj_get_display(screen),prefs.theme);
	aux_theme_pack_release(pack);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	lv_obj_set_style_bg_color(screen,aux_m3_scheme_current()->scrim,0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_80,0);
	card=aux_m3_card(screen,AUX_M3_CARD_FILLED);
	int32_t width=aux_lv_window_client(s->window)->caps.width;
	int32_t height=aux_lv_window_client(s->window)->caps.height;
	lv_obj_set_width(card,width>aux_m3_dp(600)?aux_m3_dp(560):width-aux_m3_dp(24));
	lv_obj_set_height(card,LV_SIZE_CONTENT);
	lv_obj_set_style_max_height(card,height-aux_m3_dp(24),0);
	lv_obj_set_style_radius(card,aux_m3_dp(28),0);
	lv_obj_set_style_pad_all(card,aux_m3_dp(24),0);
	lv_obj_set_style_pad_row(card,aux_m3_dp(16),0);
	lv_obj_set_flex_flow(card,LV_FLEX_FLOW_COLUMN);
	lv_obj_center(card);
	icon=shell_icon_for_notification(item->request.icon,NULL,NULL);
	if(icon){lv_obj_t*image=lv_image_create(card);lv_image_set_src(image,icon);}
	label=aux_m3_text(card,AUX_M3_TEXT_TITLE,item->request.title);
	lv_obj_set_width(label,LV_PCT(100));
	if(item->pid)snprintf(identity,sizeof(identity),"%s (uid %u, pid %d)",
		item->request.requester[0]?item->request.requester:"Application",item->uid,item->pid);
	else snprintf(identity,sizeof(identity),"%s (kernel)",item->request.requester);
	label=aux_m3_text(card,AUX_M3_TEXT_LABEL,identity);lv_obj_set_width(label,LV_PCT(100));
	label=aux_m3_text(card,AUX_M3_TEXT_BODY,item->request.body);lv_obj_set_width(label,LV_PCT(100));
	if(item->request.remember){
		s->remember=lv_checkbox_create(card);
		lv_checkbox_set_text(s->remember,item->origin[0]?"Always allow from this computer":"Remember this choice");
		lv_obj_set_width(s->remember,LV_PCT(100));
	}
	row=lv_obj_create(card);lv_obj_remove_style_all(row);
	lv_obj_set_width(row,LV_PCT(100));lv_obj_set_height(row,LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row,width<aux_m3_dp(480)?LV_FLEX_FLOW_COLUMN:LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_gap(row,aux_m3_dp(8),0);
	for(unsigned i=0;i<item->request.count;i++){
		lv_obj_t*button=aux_m3_button(row,i?AUX_M3_BUTTON_FILLED:AUX_M3_BUTTON_TEXT,NULL,item->request.choices[i]);
		if(!i)first=button;
		lv_obj_set_user_data(button,(void*)(uintptr_t)i);
		lv_obj_add_event_cb(button,choose,LV_EVENT_CLICKED,s);
	}
	if(first)lv_group_focus_obj(first);
	s->shown=item->id;s->raise=true;s->last_tick=portal_now();
	if(aux_lv_window_present(s->window)<0)return -1;
	return s->ops?0:gui_wm_client_show_modal(NULL,aux_lv_window_id(s->window));
}

void portal_ui_close(portal*s){
	if(s->chooser)portal_chooser_close(s);
	else{
		if(s->window&&!s->ops)(void)gui_wm_client_hide_modal(NULL,aux_lv_window_id(s->window));
		if(s->window)aux_lv_window_destroy(s->window);
	}
	s->window=NULL;s->remember=NULL;s->shown=0;s->answer=false;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lock.h"
#include<gui/i18n.h>
#include<errno.h>
#include<lvgl.h>
#include<stdio.h>
#include<string.h>

static void shell_lock_refresh_pin(shell_lock*lock){
	char dots[17];
	size_t length,index;
	if(!lock||!lock->pin_label)return;
	length=strlen(lock->pin_buf);
	if(length>=sizeof(dots))length=sizeof(dots)-1;
	for(index=0;index<length;index++)dots[index]='*';
	dots[length]=0;
	lv_label_set_text(lock->pin_label,dots[0]?dots:gui_i18n_tr("Enter PIN"));
}

static void shell_lock_try_unlock(shell_lock*lock){
	if(!lock||!lock->prefs)return;
	if(!lock->prefs->lock_pin_hash[0]||
		shell_prefs_pin_matches(lock->prefs,lock->pin_buf)){
		lock->unlocked_pending=true;
		lock->pin_buf[0]=0;
		shell_lock_refresh_pin(lock);
	}else{
		lock->pin_buf[0]=0;
		shell_lock_refresh_pin(lock);
		if(lock->hint)lv_label_set_text(lock->hint,gui_i18n_tr("Wrong PIN"));
	}
}

static void shell_lock_pin_digit(lv_event_t*event){
	shell_lock*lock=lv_event_get_user_data(event);
	uintptr_t digit=(uintptr_t)lv_obj_get_user_data(lv_event_get_target(event));
	size_t length;
	if(!lock||digit>9)return;
	length=strlen(lock->pin_buf);
	if(length+1>=sizeof(lock->pin_buf))return;
	lock->pin_buf[length]=(char)('0'+(int)digit);
	lock->pin_buf[length+1]=0;
	shell_lock_refresh_pin(lock);
}

static void shell_lock_pin_clear(lv_event_t*event){
	shell_lock*lock=lv_event_get_user_data(event);
	if(!lock)return;
	lock->pin_buf[0]=0;
	shell_lock_refresh_pin(lock);
}

static void shell_lock_pin_enter(lv_event_t*event){
	shell_lock_try_unlock(lv_event_get_user_data(event));
}

static void shell_lock_gesture(lv_event_t*event){
	shell_lock*lock=lv_event_get_user_data(event);
	lv_event_code_t code=lv_event_get_code(event);
	lv_indev_t*indev;
	lv_point_t point;
	if(!lock||!lock->active)return;
	indev=lv_indev_active();
	if(code==LV_EVENT_PRESSED&&indev){
		lv_indev_get_point(indev,&point);
		lock->dragging=true;
		lock->drag_start_y=point.y;
		return;
	}
	if(code==LV_EVENT_RELEASED&&lock->dragging){
		lock->dragging=false;
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		if(lock->drag_start_y-point.y>shell_prefs_scale(80,lock->dpi)){
			if(lock->prefs&&lock->prefs->lock_pin_hash[0]){
				lock->pin_mode=true;
				if(lock->hint)lv_label_set_text(lock->hint,gui_i18n_tr("Enter PIN"));
			}else{
				lock->unlocked_pending=true;
			}
		}
	}
}

static void shell_lock_build(shell_lock*lock){
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(lock->window);
	lv_obj_t*title,*pad;
	uint32_t btn;
	lv_obj_clean(screen);
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x10141c),0);
	lock->root=lv_obj_create(screen);
	lv_obj_set_size(lock->root,LV_PCT(100),LV_PCT(100));
	lv_obj_set_style_bg_opa(lock->root,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(lock->root,0,0);
	lv_obj_add_flag(lock->root,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(lock->root,shell_lock_gesture,LV_EVENT_ALL,lock);
	title=lv_label_create(lock->root);
	lv_label_set_text(title,"AuxiliaryOS");
	lv_obj_set_style_text_color(title,lv_color_hex(0xffffff),0);
	lv_obj_align(title,LV_ALIGN_TOP_MID,0,shell_prefs_scale(48,lock->dpi));
	lock->hint=lv_label_create(lock->root);
	lv_label_set_text(lock->hint,"Swipe up to unlock");
	lv_obj_set_style_text_color(lock->hint,lv_color_hex(0xa8b0bd),0);
	lv_obj_align(lock->hint,LV_ALIGN_CENTER,0,-shell_prefs_scale(40,lock->dpi));
	lock->pin_label=lv_label_create(lock->root);
	lv_obj_set_style_text_color(lock->pin_label,lv_color_hex(0xffffff),0);
	lv_obj_align(lock->pin_label,LV_ALIGN_CENTER,0,0);
	shell_lock_refresh_pin(lock);
	pad=lv_obj_create(lock->root);
	lv_obj_set_size(pad,shell_prefs_scale(240,lock->dpi),shell_prefs_scale(280,lock->dpi));
	lv_obj_align(pad,LV_ALIGN_BOTTOM_MID,0,-shell_prefs_scale(24,lock->dpi));
	lv_obj_set_style_bg_opa(pad,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(pad,0,0);
	lv_obj_set_layout(pad,LV_LAYOUT_GRID);
	{
		static int32_t cols[]={70,70,70,LV_GRID_TEMPLATE_LAST};
		static int32_t rows[]={56,56,56,56,LV_GRID_TEMPLATE_LAST};
		lv_obj_set_grid_dsc_array(pad,cols,rows);
	}
	for(btn=0;btn<12;btn++){
		lv_obj_t*button=lv_button_create(pad);
		lv_obj_t*label=lv_label_create(button);
		uint32_t row=btn/3,col=btn%3;
		lv_obj_set_grid_cell(
			button,LV_GRID_ALIGN_STRETCH,col,1,LV_GRID_ALIGN_STRETCH,row,1
		);
		if(btn<9){
			char text[2]={(char)('1'+btn),0};
			lv_label_set_text(label,text);
			lv_obj_set_user_data(button,(void*)(uintptr_t)(btn+1));
			lv_obj_add_event_cb(button,shell_lock_pin_digit,LV_EVENT_CLICKED,lock);
		}else if(btn==9){
			lv_label_set_text(label,"C");
			lv_obj_add_event_cb(button,shell_lock_pin_clear,LV_EVENT_CLICKED,lock);
		}else if(btn==10){
			lv_label_set_text(label,"0");
			lv_obj_set_user_data(button,(void*)(uintptr_t)0);
			lv_obj_add_event_cb(button,shell_lock_pin_digit,LV_EVENT_CLICKED,lock);
		}else{
			lv_label_set_text(label,"OK");
			lv_obj_add_event_cb(button,shell_lock_pin_enter,LV_EVENT_CLICKED,lock);
		}
		lv_obj_center(label);
	}
}

int shell_lock_open(
	shell_lock*lock,unsigned output,uint32_t dpi,shell_prefs*prefs
){
	struct aux_lv_window_create options;
	struct window_ioctl_caps caps;
	gui_window_client probe;
	if(!lock||!prefs){errno=EINVAL;return -1;}
	memset(lock,0,sizeof(*lock));
	lock->output=output;
	lock->dpi=dpi?dpi:SHELL_PREFS_DPI_DEFAULT;
	lock->prefs=prefs;
	gui_window_client_init(&probe);
	if(gui_window_client_open(&probe,output,true)<0)return -1;
	if(gui_window_client_get_caps(&probe,&caps)<0){
		int saved=errno;
		(void)gui_window_client_close(&probe);
		errno=saved;
		return -1;
	}
	(void)gui_window_client_close(&probe);
	options=(struct aux_lv_window_create){
		.output=output,
		.width=caps.width,
		.height=caps.height,
		.dpi=lock->dpi,
		.title="Lock Screen",
	};
	lock->window=aux_lv_window_create(&options);
	if(!lock->window)return -1;
	shell_lock_build(lock);
	(void)gui_window_client_set_visible(aux_lv_window_client(lock->window),false,2);
	(void)gui_window_client_restack(
		aux_lv_window_client(lock->window),WINDOW_RESTACK_LOWER,3
	);
	aux_lv_window_set_refresh(lock->window,false);
	lock->active=false;
	return 0;
}

void shell_lock_close(shell_lock*lock){
	if(!lock)return;
	if(lock->window)aux_lv_window_destroy(lock->window);
	memset(lock,0,sizeof(*lock));
}

void shell_lock_show(shell_lock*lock){
	if(!lock||!lock->window)return;
	lock->active=true;
	lock->pin_mode=false;
	lock->pin_buf[0]=0;
	if(lock->hint)lv_label_set_text(lock->hint,"Swipe up to unlock");
	shell_lock_refresh_pin(lock);
	(void)gui_window_client_set_visible(aux_lv_window_client(lock->window),true,3);
	(void)gui_window_client_restack(
		aux_lv_window_client(lock->window),WINDOW_RESTACK_RAISE,4
	);
	aux_lv_window_set_refresh(lock->window,true);
	aux_lv_window_become_default(lock->window);
	aux_lv_tick(16);
	aux_lv_timer_handler();
	(void)aux_lv_window_present(lock->window);
}

void shell_lock_hide(shell_lock*lock){
	if(!lock||!lock->window)return;
	lock->active=false;
	(void)gui_window_client_set_visible(aux_lv_window_client(lock->window),false,5);
	(void)gui_window_client_restack(
		aux_lv_window_client(lock->window),WINDOW_RESTACK_LOWER,6
	);
	aux_lv_window_set_refresh(lock->window,false);
}

int shell_lock_poll(shell_lock*lock,int timeout_ms){
	if(!lock||!lock->window||!lock->active)return 0;
	return aux_lv_window_poll(lock->window,timeout_ms);
}

bool shell_lock_consume_unlock(shell_lock*lock){
	bool unlocked;
	if(!lock)return false;
	unlocked=lock->unlocked_pending;
	lock->unlocked_pending=false;
	if(unlocked)shell_lock_hide(lock);
	return unlocked;
}

void shell_lock_refresh_i18n(shell_lock*lock){
	if(!lock||!lock->window||!lock->active)return;
	shell_lock_refresh_pin(lock);
	if(lock->hint){
		if(lock->pin_mode)lv_label_set_text(lock->hint,gui_i18n_tr("Enter PIN"));
	}
	(void)aux_lv_window_present(lock->window);
}

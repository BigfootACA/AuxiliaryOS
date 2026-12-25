/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"lock.h"
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/wm-client.h>
#include"../gui/lvgl-gfx2d.h"
#include<errno.h>
#include<lvgl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

/* Lengths at SHELL_PREFS_DPI_DEFAULT. */
#define SHELL_LOCK_KEY_SIZE 72
#define SHELL_LOCK_KEY_GAP 16
#define SHELL_LOCK_SWIPE_DISTANCE 80

static int32_t shell_lock_px(const shell_lock*lock,int32_t length){
	return (int32_t)shell_prefs_scale((uint32_t)length,lock->dpi);
}

/* A dot per digit typed, spaced so the count reads at a glance. */
static void shell_lock_refresh_pin(shell_lock*lock){
	char dots[sizeof(lock->pin_buf)*4U];
	size_t length,used=0;
	if(!lock||!lock->pin_label)return;
	length=strlen(lock->pin_buf);
	for(size_t index=0;index<length&&used+5U<sizeof(dots);index++){
		memcpy(dots+used,"\xE2\x80\xA2",3U);
		used+=3U;
		if(index+1U<length)dots[used++]=' ';
	}
	dots[used]=0;
	lv_label_set_text(lock->pin_label,dots);
}

/* The keypad once a PIN is asked for; the swipe prompt until then. */
static void shell_lock_update_mode(shell_lock*lock){
	if(!lock||!lock->keypad||!lock->swipe)return;
	if(lock->pin_mode){
		lv_obj_remove_flag(lock->keypad,LV_OBJ_FLAG_HIDDEN);
		lv_obj_add_flag(lock->swipe,LV_OBJ_FLAG_HIDDEN);
	}else{
		lv_obj_add_flag(lock->keypad,LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(lock->swipe,LV_OBJ_FLAG_HIDDEN);
	}
}

static void shell_lock_tick(lv_timer_t*timer){
	shell_lock*lock=lv_timer_get_user_data(timer);
	char text[32];
	time_t now=time(NULL);
	struct tm local;
	if(!lock||!lock->clock||!localtime_r(&now,&local))return;
	if(strftime(text,sizeof(text),"%H:%M",&local)&&strcmp(lv_label_get_text(lock->clock),text))
		lv_label_set_text(lock->clock,text);
	if(strftime(text,sizeof(text),"%Y-%m-%d",&local)&&strcmp(lv_label_get_text(lock->date),text))
		lv_label_set_text(lock->date,text);
}

/* The line over the keypad: a prompt, or a refusal in the error colour. */
static void shell_lock_set_hint(shell_lock*lock,const char*text,bool error){
	aux_m3_scheme scheme;
	if(!lock||!lock->hint)return;
	aux_m3_scheme_for(&scheme,lock->prefs?lock->prefs->theme:SHELL_PREFS_THEME_DARK);
	if(strcmp(lv_label_get_text(lock->hint),text))lv_label_set_text(lock->hint,text);
	lv_obj_set_style_text_color(lock->hint,error?scheme.error:scheme.on_surface,0);
}

static void shell_lock_try_unlock(shell_lock*lock){
	if(!lock||!lock->prefs)return;
	if(!lock->prefs->lock_pin_hash[0]||
		shell_prefs_pin_matches(lock->prefs,lock->pin_buf)){
		lock->unlocked_pending=true;
		explicit_bzero(lock->pin_buf,sizeof(lock->pin_buf));
		shell_lock_refresh_pin(lock);
	}else{
		explicit_bzero(lock->pin_buf,sizeof(lock->pin_buf));
		shell_lock_refresh_pin(lock);
		shell_lock_set_hint(lock,_("Wrong PIN"),true);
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
	/* A new attempt takes the refusal away. */
	shell_lock_set_hint(lock,_("Enter PIN"),false);
	shell_lock_refresh_pin(lock);
}

static void shell_lock_pin_backspace(lv_event_t*event){
	shell_lock*lock=lv_event_get_user_data(event);
	size_t length;
	if(!lock)return;
	length=strlen(lock->pin_buf);
	if(length)lock->pin_buf[length-1]=0;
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
	if((code==LV_EVENT_RELEASED||code==LV_EVENT_PRESS_LOST)&&lock->dragging){
		lock->dragging=false;
		if(!indev)return;
		lv_indev_get_point(indev,&point);
		if(lock->drag_start_y-point.y>shell_lock_px(lock,SHELL_LOCK_SWIPE_DISTANCE)){
			if(lock->prefs&&lock->prefs->lock_pin_hash[0]){
				lock->pin_mode=true;
				shell_lock_set_hint(lock,_("Enter PIN"),false);
				shell_lock_update_mode(lock);
			}else{
				lock->unlocked_pending=true;
			}
		}
	}
}

/* A plain box that lays out its children and takes no taps of its own. */
static lv_obj_t*shell_lock_box(lv_obj_t*parent,lv_flex_flow_t flow){
	lv_obj_t*box=lv_obj_create(parent);
	lv_obj_remove_style_all(box);
	lv_obj_set_size(box,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(box,flow);
	lv_obj_set_flex_align(box,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(box,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_remove_flag(box,LV_OBJ_FLAG_SCROLLABLE);
	return box;
}

static lv_obj_t*shell_lock_label(lv_obj_t*parent,const char*text,uint32_t size,lv_color_t color){
	lv_obj_t*label=lv_label_create(parent);
	lv_label_set_text(label,text);
	lv_obj_set_style_text_font(label,aux_lv_font_px(size),0);
	lv_obj_set_style_text_color(label,color,0);
	return label;
}

static lv_obj_t*shell_lock_key(
	shell_lock*lock,lv_obj_t*grid,const aux_m3_scheme*scheme,const char*text,
	uint32_t column,uint32_t row,lv_event_cb_t callback
){
	lv_obj_t*button=lv_button_create(grid);
	lv_obj_t*label=lv_label_create(button);
	lv_obj_set_style_radius(button,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_bg_color(button,scheme->surface_container_highest,0);
	lv_obj_set_style_bg_opa(button,LV_OPA_COVER,0);
	lv_obj_set_style_bg_color(button,scheme->secondary_container,LV_STATE_PRESSED);
	lv_obj_set_style_shadow_width(button,0,0);
	lv_obj_set_style_border_width(button,0,0);
	lv_obj_set_style_text_color(button,scheme->on_surface,0);
	lv_obj_set_style_text_font(label,aux_lv_font_px(28),0);
	lv_label_set_text(label,text);
	lv_obj_center(label);
	lv_obj_set_grid_cell(button,LV_GRID_ALIGN_STRETCH,(int32_t)column,1,LV_GRID_ALIGN_STRETCH,(int32_t)row,1);
	lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,lock);
	return button;
}

void shell_lock_set_backdrop(shell_lock*lock,lv_image_dsc_t*image){
	lv_image_dsc_t*old;
	if(!lock||!lock->root){free(image);return;}
	if((old=lock->backdrop_image)){
		if(!image)lv_image_set_src(lock->backdrop,NULL);
		aux_lv_gfx2d_release_image(lv_obj_get_display(lock->root),old->data);
	}
	if(image&&!lock->backdrop){
		lock->backdrop=lv_image_create(lv_obj_get_parent(lock->root));
		lv_obj_set_size(lock->backdrop,LV_PCT(100),LV_PCT(100));
		lv_image_set_inner_align(lock->backdrop,LV_IMAGE_ALIGN_STRETCH);
		lv_obj_remove_flag(lock->backdrop,LV_OBJ_FLAG_CLICKABLE);
		lv_obj_move_to_index(lock->backdrop,0);
	}
	if(image)lv_image_set_src(lock->backdrop,image);
	lock->backdrop_image=image;
	if(lock->backdrop){
		if(image)lv_obj_remove_flag(lock->backdrop,LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(lock->backdrop,LV_OBJ_FLAG_HIDDEN);
	}
	free(old);
}

static void shell_lock_build(shell_lock*lock){
	static int32_t columns[4],rows[5];
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(lock->window);
	aux_m3_scheme scheme;
	lv_obj_t*top,*button;
	int32_t key=shell_lock_px(lock,SHELL_LOCK_KEY_SIZE);
	/* The lock screen keeps the dark scheme whatever the desktop's, over its own backdrop. */
	aux_m3_scheme_for(&scheme,lock->prefs&&lock->prefs->theme==SHELL_PREFS_THEME_HIGH_CONTRAST?
		SHELL_PREFS_THEME_HIGH_CONTRAST:SHELL_PREFS_THEME_DARK);
	lv_obj_clean(screen);
	lv_obj_set_style_bg_color(screen,scheme.surface_container_low,0);
	lv_obj_set_style_bg_grad_color(screen,scheme.surface_container_lowest,0);
	lv_obj_set_style_bg_grad_dir(screen,LV_GRAD_DIR_VER,0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lock->root=lv_obj_create(screen);
	lv_obj_remove_style_all(lock->root);
	lv_obj_set_size(lock->root,LV_PCT(100),LV_PCT(100));
	lv_obj_set_flex_flow(lock->root,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(lock->root,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_ver(lock->root,shell_lock_px(lock,48),0);
	lv_obj_remove_flag(lock->root,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_add_flag(lock->root,LV_OBJ_FLAG_CLICKABLE);
	lv_obj_add_event_cb(lock->root,shell_lock_gesture,LV_EVENT_ALL,lock);

	top=shell_lock_box(lock->root,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(top,shell_lock_px(lock,4),0);
	lock->clock=shell_lock_label(top,"--:--",88,scheme.on_surface);
	lock->date=shell_lock_label(top,"",18,scheme.on_surface_variant);
	lv_obj_set_flex_grow(shell_lock_box(lock->root,LV_FLEX_FLOW_ROW),1);

	lock->keypad=shell_lock_box(lock->root,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(lock->keypad,shell_lock_px(lock,12),0);
	lock->hint=shell_lock_label(lock->keypad,_("Enter PIN"),18,scheme.on_surface);
	lock->pin_label=shell_lock_label(lock->keypad,"",28,scheme.primary);
	lv_obj_set_style_min_height(lock->pin_label,lv_font_get_line_height(aux_lv_font_px(28)),0);
	{
		lv_obj_t*grid=lv_obj_create(lock->keypad);
		lv_obj_remove_style_all(grid);
		for(unsigned index=0;index<3U;index++)columns[index]=key;
		columns[3]=LV_GRID_TEMPLATE_LAST;
		for(unsigned index=0;index<4U;index++)rows[index]=key;
		rows[4]=LV_GRID_TEMPLATE_LAST;
		lv_obj_set_grid_dsc_array(grid,columns,rows);
		lv_obj_set_style_pad_gap(grid,shell_lock_px(lock,SHELL_LOCK_KEY_GAP),0);
		lv_obj_set_size(grid,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
		lv_obj_remove_flag(grid,LV_OBJ_FLAG_SCROLLABLE);
		for(uint32_t digit=1;digit<=9U;digit++){
			char text[2]={(char)('0'+digit),0};
			button=shell_lock_key(lock,grid,&scheme,text,(digit-1U)%3U,(digit-1U)/3U,shell_lock_pin_digit);
			lv_obj_set_user_data(button,(void*)(uintptr_t)digit);
		}
		(void)shell_lock_key(lock,grid,&scheme,LV_SYMBOL_BACKSPACE,0,3,shell_lock_pin_backspace);
		button=shell_lock_key(lock,grid,&scheme,"0",1,3,shell_lock_pin_digit);
		lv_obj_set_user_data(button,(void*)(uintptr_t)0);
		button=shell_lock_key(lock,grid,&scheme,LV_SYMBOL_OK,2,3,shell_lock_pin_enter);
		lv_obj_set_style_bg_color(button,scheme.primary,0);
		lv_obj_set_style_text_color(button,scheme.on_primary,0);
	}

	lock->swipe=shell_lock_box(lock->root,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(lock->swipe,shell_lock_px(lock,4),0);
	(void)shell_lock_label(lock->swipe,LV_SYMBOL_UP,20,scheme.on_surface_variant);
	(void)shell_lock_label(lock->swipe,_("Swipe up to unlock"),16,scheme.on_surface_variant);

	shell_lock_refresh_pin(lock);
	shell_lock_update_mode(lock);
	if(!lock->ticker)lock->ticker=lv_timer_create(shell_lock_tick,1000,lock);
	shell_lock_tick(lock->ticker);
}

int shell_lock_open(
	shell_lock*lock,unsigned output,uint32_t dpi,shell_prefs*prefs
){
	struct aux_lv_window_create options;
	gui_window_caps caps;
	if(!lock||!prefs){errno=EINVAL;return -1;}
	memset(lock,0,sizeof(*lock));
	lock->output=output;
	lock->dpi=dpi?dpi:SHELL_PREFS_DPI_DEFAULT;
	lock->prefs=prefs;
	if(gui_window_output_caps(output,&caps)<0)return -1;
	options=(struct aux_lv_window_create){
		.output=output,
		.width=caps.width,
		.height=caps.height,
		.dpi=lock->dpi,
		.title="Lock Screen",
		.role=WINDOW_ROLE_SHELL,
		.start_hidden=true,
		.secure_input=true,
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
	if(lock->ticker)lv_timer_delete(lock->ticker);
	shell_lock_set_backdrop(lock,NULL);
	if(lock->window)aux_lv_window_destroy(lock->window);
	memset(lock,0,sizeof(*lock));
}

int shell_lock_prepare(shell_lock*lock){
	if(!lock||!lock->window){errno=EINVAL;return -1;}
	/* What it was sent on its way out last time unlocks nothing now. */
	(void)aux_lv_window_poll(lock->window,0);
	aux_lv_timer_handler();
	lock->unlocked_pending=lock->dragging=false;
	lock->active=true;
	lock->pin_mode=false;
	lock->pin_buf[0]=0;
	shell_lock_set_hint(lock,_("Enter PIN"),false);
	shell_lock_refresh_pin(lock);
	shell_lock_update_mode(lock);
	shell_lock_tick(lock->ticker);
	aux_lv_window_set_refresh(lock->window,true);
	aux_lv_window_become_default(lock->window);
	aux_lv_tick(16);
	aux_lv_timer_handler();
	(void)aux_lv_window_present(lock->window);
	return 0;
}

int shell_lock_show(shell_lock*lock){
	if(!lock||!lock->window){errno=EINVAL;return -1;}
	if(aux_lv_window_set_screen_on(lock->window,true)<0)return -1;
	lv_obj_invalidate(aux_lv_window_screen(lock->window));
	aux_lv_timer_handler();
	(void)aux_lv_window_present(lock->window);
	return 0;
}

void shell_lock_hide(shell_lock*lock,bool lower){
	if(!lock||!lock->window)return;
	lock->active=false;
	(void)aux_lv_window_set_screen_on(lock->window,false);
	if(lower)(void)gui_window_client_restack(
		aux_lv_window_client(lock->window),WINDOW_RESTACK_LOWER,6
	);
	aux_lv_window_set_refresh(lock->window,false);
}

int shell_lock_poll(shell_lock*lock,int timeout_ms){
	if(!lock||!lock->window||!lock->active)return 0;
	return aux_lv_window_poll(lock->window,timeout_ms);
}

bool shell_lock_consume_unlock(shell_lock*lock){
	if(!lock||!lock->window||!lock->unlocked_pending)return false;
	lock->unlocked_pending=false;
	return true;
}

void shell_lock_refresh_i18n(shell_lock*lock){
	if(!lock||!lock->window||!lock->active)return;
	shell_lock_refresh_pin(lock);
	shell_lock_set_hint(lock,_("Enter PIN"),false);
	(void)aux_lv_window_present(lock->window);
}

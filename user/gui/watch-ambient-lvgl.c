/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/image-animation.h>
#include<gui/watch-ambient-lvgl.h>
#include<errno.h>
#include<string.h>

static aux_lv_window*ambient_lv_window(void*opaque){
	gui_watch_ambient_lvgl_binding*binding=opaque;
	return binding?binding->window:NULL;
}

static int ambient_lv_refresh(void*opaque,bool enabled){
	aux_lv_window*window=ambient_lv_window(opaque);
	if(!window){errno=EINVAL;return -1;}
	aux_lv_window_set_refresh(window,enabled);
	return 0;
}

static int ambient_lv_damage(void*opaque,bool skipped){
	aux_lv_window*window=ambient_lv_window(opaque);
	if(!window){errno=EINVAL;return -1;}
	aux_lv_window_skip_flush_damage(window,skipped);
	return 0;
}

static int ambient_lv_timers(void*opaque,bool paused){
	(void)opaque;
	return aux_lv_window_set_timers_paused(paused);
}

static int ambient_lv_animations(void*opaque,bool paused){
	(void)opaque;
	if(paused)gui_image_animation_pause_all();
	else gui_image_animation_resume_all();
	return 0;
}

static int ambient_lv_gpu(void*opaque,bool held){
	aux_lv_window*window=ambient_lv_window(opaque);
	if(!window){errno=EINVAL;return -1;}
	return aux_lv_window_set_gpu_enabled(window,held);
}

static int ambient_lv_input(void*opaque,bool enabled){
	aux_lv_window*window=ambient_lv_window(opaque);
	if(!window){errno=EINVAL;return -1;}
	return aux_lv_window_set_input_enabled(window,enabled);
}

static int ambient_lv_frame(void*opaque,bool enabled){
	aux_lv_window*window=ambient_lv_window(opaque);
	if(!window){errno=EINVAL;return -1;}
	return aux_lv_window_set_frame_authority(window,enabled);
}

static int ambient_lv_cancel(void*opaque){
	aux_lv_window*window=ambient_lv_window(opaque);
	if(!window){errno=EINVAL;return -1;}
	return aux_lv_window_cancel_input(window);
}

static int ambient_lv_period(void*opaque,uint32_t period_ms){
	aux_lv_window*window=ambient_lv_window(opaque);
	if(!window){errno=EINVAL;return -1;}
	return aux_lv_window_set_refresh_period(window,period_ms);
}

static int ambient_lv_screen(void*opaque,bool on){
	gui_watch_ambient_lvgl_binding*binding=opaque;
	int result;
	if(!binding||!binding->window){errno=EINVAL;return -1;}
	if(binding->screen_power){
		result=binding->screen_power(binding->opaque,on);
		if(result<0)return result;
	}
	return aux_lv_window_set_screen_on(binding->window,on);
}

static int ambient_lv_render(void*opaque,const gui_watch_ambient_event*event,
	uint32_t background_argb){
	gui_watch_ambient_lvgl_binding*binding=opaque;
	lv_obj_t*screen;
	if(!binding||!binding->window||!event){errno=EINVAL;return -1;}
	screen=(lv_obj_t*)aux_lv_window_screen(binding->window);
	if(!screen){errno=ENODEV;return -1;}
	if(binding->draw&&binding->draw(binding->opaque,screen,event,background_argb)<0)return -1;
	if(!binding->draw){
		lv_obj_set_style_bg_color(screen,lv_color_hex(background_argb&UINT32_C(0x00ffffff)),0);
		lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
		lv_obj_invalidate(screen);
	}
	lv_refr_now((lv_display_t*)aux_lv_window_display(binding->window));
	return aux_lv_window_present_full(binding->window);
}

static int ambient_lv_restore(void*opaque){
	gui_watch_ambient_lvgl_binding*binding=opaque;
	lv_obj_t*screen;
	if(!binding||!binding->window){errno=EINVAL;return -1;}
	screen=(lv_obj_t*)aux_lv_window_screen(binding->window);
	if(screen){
		lv_obj_invalidate(screen);
		lv_refr_now((lv_display_t*)aux_lv_window_display(binding->window));
	}
	return aux_lv_window_present_full(binding->window);
}

int gui_watch_ambient_bind_lvgl(
	gui_watch_ambient_state*state,gui_watch_ambient_lvgl_binding*binding,
	aux_lv_window*window,gui_watch_ambient_draw_fn draw,
	gui_watch_ambient_screen_power_fn screen_power,void*opaque
){
	gui_watch_ambient_hooks hooks={
		.refresh=ambient_lv_refresh,.damage=ambient_lv_damage,
		.timers=ambient_lv_timers,.animations=ambient_lv_animations,
		.gpu=ambient_lv_gpu,.input=ambient_lv_input,
		.frame_authority=ambient_lv_frame,.cancel_pending_input=ambient_lv_cancel,
		.screen=ambient_lv_screen,.refresh_period=ambient_lv_period,
		.render=ambient_lv_render,.restore_scene=ambient_lv_restore,
	};
	gui_watch_ambient_resources resources;
	if(!state||!binding||!window||!aux_lv_window_alive(window)){errno=EINVAL;return -1;}
	memset(binding,0,sizeof(*binding));
	binding->window=window;
	binding->draw=draw;
	binding->screen_power=screen_power;
	binding->opaque=opaque;
	if(gui_watch_ambient_bind(state,&hooks,binding)<0)return -1;
	resources=(gui_watch_ambient_resources){
		.refresh_enabled=aux_lv_window_refresh_enabled(window),
		.damage_skipped=aux_lv_window_flush_damage_skipped(window),
		.timers_paused=aux_lv_window_timers_paused(),
		.animations_paused=gui_image_animation_ambient_paused(),
		.gpu_held=aux_lv_window_gpu_enabled(window),
		.input_enabled=aux_lv_window_input_enabled(window),
		.screen_on=aux_lv_window_screen_on(window),
		.frame_authority=aux_lv_window_frame_authority(window),
		.refresh_period_ms=aux_lv_window_refresh_period(window),
	};
	if(!resources.refresh_period_ms)resources.refresh_period_ms=LV_DEF_REFR_PERIOD;
	return gui_watch_ambient_set_resources(state,&resources);
}

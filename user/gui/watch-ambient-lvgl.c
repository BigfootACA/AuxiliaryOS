/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/image-animation.h>
#include<gui/watch-ambient-lvgl.h>
#include<errno.h>
#include<string.h>

#define GUI_WATCH_AMBIENT_LVGL_OWNER_MAGIC UINT32_C(0x414d424f)

static int ambient_owner_enter_local(
	gui_watch_ambient_lvgl_owner*owner,uint64_t now_ms
);
static int ambient_owner_action_local(
	gui_watch_ambient_lvgl_owner*owner,gui_watch_ambient_input action,
	uint64_t generation
);
static int ambient_owner_restore(gui_watch_ambient_state*state);
static int ambient_owner_queue(
	gui_watch_ambient_lvgl_owner*owner,gui_watch_ambient_input action,
	uint64_t now_ms,uint64_t generation
);
static void ambient_owner_clear_observers(gui_watch_ambient_lvgl_owner*owner);

static void ambient_owner_detach_observers(
	gui_watch_ambient_lvgl_owner*owner,bool destroy_state
){
	if(!owner)return;
	ambient_owner_clear_observers(owner);
	owner->binding.window=NULL;
	owner->window=NULL;
	if(destroy_state){
		owner->attached=false;
		owner->state=NULL;
		owner->magic=0;
		(void)pthread_mutex_destroy(&owner->command_lock);
	}
}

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
	aux_lv_window*window=ambient_lv_window(opaque);
	if(!window){errno=EINVAL;return -1;}
	return aux_lv_window_set_scene_timers_paused(window,paused);
}

static int ambient_lv_animations(void*opaque,bool paused){
	gui_watch_ambient_lvgl_binding*binding=opaque;
	aux_lv_window*window=ambient_lv_window(opaque);
	int result;
	if(!window||!binding){errno=EINVAL;return -1;}
	result=aux_lv_window_set_scene_animations_paused(window,paused);
	if(result<0)return result;
	if(paused){
		result=gui_image_animation_pause_display(aux_lv_window_display(window));
		if(result<0){
			(void)aux_lv_window_set_scene_animations_paused(window,false);
			return result;
		}
		binding->image_scope_entered=true;
		return 0;
	}
	if(binding->image_scope_entered){
		result=gui_image_animation_resume_display(aux_lv_window_display(window));
		if(result<0)return result;
		binding->image_scope_entered=false;
	}
	return aux_lv_window_set_scene_animations_paused(window,false);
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
	if(!binding||!binding->window){errno=EINVAL;return -1;}
	if(binding->keep_window_visible)return 0;
	return aux_lv_window_set_screen_on(binding->window,on);
}

static int ambient_lv_get_brightness(void*opaque,uint32_t*level){
	gui_watch_ambient_lvgl_binding*binding=opaque;
	if(!binding||!level){errno=EINVAL;return -1;}
	if(binding->get_brightness)
		return binding->get_brightness(binding->power_opaque,level);
	*level=binding->brightness;
	return 0;
}

static int ambient_lv_set_brightness(void*opaque,uint32_t level){
	gui_watch_ambient_lvgl_binding*binding=opaque;
	int result;
	if(!binding||level>100U){errno=EINVAL;return -1;}
	if(binding->set_brightness){
		result=binding->set_brightness(binding->power_opaque,level);
		if(result<0)return result;
	}
	binding->brightness=level;
	return 0;
}

static int ambient_lv_panel_power(void*opaque,bool on){
	gui_watch_ambient_lvgl_binding*binding=opaque;
	int result;
	if(!binding){errno=EINVAL;return -1;}
	if(binding->panel_power){
		result=binding->panel_power(binding->power_opaque,on);
		if(result<0)return result;
	}
	binding->panel_on=on;
	return 0;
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
	return aux_lv_window_present_ambient(binding->window);
}

static int ambient_lv_restore(void*opaque){
	gui_watch_ambient_lvgl_binding*binding=opaque;
	lv_obj_t*screen;
	if(!binding||!binding->window){errno=EINVAL;return -1;}
	screen=(lv_obj_t*)aux_lv_window_screen(binding->window);
	if(binding->draw&&binding->draw(binding->opaque,screen,NULL,
		gui_watch_ambient_background_argb())<0)return -1;
	if(screen){
		lv_obj_invalidate(screen);
		lv_refr_now((lv_display_t*)aux_lv_window_display(binding->window));
	}
	return aux_lv_window_present_ambient(binding->window);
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
		.get_brightness=ambient_lv_get_brightness,
		.set_brightness=ambient_lv_set_brightness,
		.panel_power=ambient_lv_panel_power,
		.render=ambient_lv_render,.restore_scene=ambient_lv_restore,
	};
	gui_watch_ambient_resources resources;
	if(!state||!binding||!window||!aux_lv_window_alive(window)){errno=EINVAL;return -1;}
	memset(binding,0,sizeof(*binding));
	binding->window=window;
	binding->draw=draw;
	binding->screen_power=screen_power;
	binding->panel_power=screen_power;
	binding->opaque=opaque;
	binding->power_opaque=opaque;
	binding->brightness=100U;
	binding->panel_on=aux_lv_window_screen_on(window);
	if(gui_watch_ambient_bind(state,&hooks,binding)<0)return -1;
	if(aux_lv_window_register_scene_timer(
		window,lv_display_get_refr_timer((lv_display_t*)aux_lv_window_display(window))
	)<0){
		int saved=errno;
		(void)gui_watch_ambient_unbind(state);
		errno=saved;
		return -1;
	}
	resources=(gui_watch_ambient_resources){
		.refresh_enabled=aux_lv_window_refresh_enabled(window),
		.damage_skipped=aux_lv_window_flush_damage_skipped(window),
		.timers_paused=aux_lv_window_scene_timers_paused(window),
		.animations_paused=aux_lv_window_scene_animations_paused(window),
		.gpu_held=aux_lv_window_gpu_enabled(window),
		.input_enabled=aux_lv_window_input_enabled(window),
		.screen_on=aux_lv_window_screen_on(window),
		.frame_authority=aux_lv_window_frame_authority(window),
		.panel_on=aux_lv_window_screen_on(window),.brightness=binding->brightness,
		.refresh_period_ms=aux_lv_window_refresh_period(window),
	};
	if(!resources.refresh_period_ms)resources.refresh_period_ms=LV_DEF_REFR_PERIOD;
	if(gui_watch_ambient_set_resources(state,&resources)<0){
		int saved=errno;
		(void)gui_watch_ambient_unbind(state);
		errno=saved;
		return -1;
	}
	return 0;
}

int gui_watch_ambient_lvgl_set_power_hooks(
	gui_watch_ambient_lvgl_binding*binding,
	gui_watch_ambient_brightness_get_fn get_brightness,
	gui_watch_ambient_brightness_set_fn set_brightness,
	gui_watch_ambient_screen_power_fn panel_power,void*opaque
){
	if(!binding){errno=EINVAL;return -1;}
	binding->get_brightness=get_brightness;
	binding->set_brightness=set_brightness;
	binding->panel_power=panel_power;
	binding->power_opaque=opaque;
	return 0;
}

static void ambient_owner_deadline(gui_watch_ambient_lvgl_owner*owner){
	if(!owner||!owner->state||!gui_watch_ambient_active(owner->state)||
		owner->state->suspended){
		if(owner)owner->next_deadline_ms=UINT64_MAX;
		return;
	}
	owner->deadline_generation=gui_watch_ambient_generation(owner->state);
	owner->next_deadline_ms=owner->state->next_update_ms<owner->state->next_movement_ms?
		owner->state->next_update_ms:owner->state->next_movement_ms;
}

static int ambient_owner_enter_local(
	gui_watch_ambient_lvgl_owner*owner,uint64_t now_ms
){
	if(!owner||!owner->attached||!owner->state){errno=EINVAL;return -1;}
	if(gui_watch_ambient_enter_at(owner->state,now_ms)<0)return -1;
	if(owner->ipc_started&&gui_watch_ambient_ipc_sync(&owner->ipc)<0)return -1;
	ambient_owner_deadline(owner);
	return gui_watch_ambient_lvgl_owner_poll(owner,now_ms);
}

static int ambient_owner_signal_local(
	gui_watch_ambient_lvgl_owner*owner,gui_watch_ambient_input signal,
	uint64_t generation,gui_watch_ambient_event*event
){
	gui_watch_ambient_event local_event;
	if(!event)event=&local_event;
	if(owner->ipc_started){
		if(gui_watch_ambient_ipc_signal(&owner->ipc,signal,generation,event)<0)return -1;
	}else if(gui_watch_ambient_signal(owner->state,signal,generation,event)<0)
		return -1;
	if(owner->ipc_started&&gui_watch_ambient_ipc_sync(&owner->ipc)<0)return -1;
	ambient_owner_deadline(owner);
	return 0;
}

static int ambient_owner_action_local(
	gui_watch_ambient_lvgl_owner*owner,gui_watch_ambient_input action,
	uint64_t generation
){
	if(action==GUI_WATCH_AMBIENT_SIGNAL_ENTER)
		return ambient_owner_enter_local(owner,owner->state->last_ms);
	if(action==GUI_WATCH_AMBIENT_SIGNAL_LEAVE){
		if(gui_watch_ambient_leave(owner->state,generation)<0)return -1;
		if(owner->ipc_started&&gui_watch_ambient_ipc_sync(&owner->ipc)<0)return -1;
		ambient_owner_deadline(owner);
		return 0;
	}
	return ambient_owner_signal_local(owner,action,generation,NULL);
}

static int ambient_owner_ipc_action(
	void*opaque,gui_watch_ambient_input action,uint64_t generation
){
	gui_watch_ambient_lvgl_owner*owner=opaque;
	if(!pthread_equal(pthread_self(),owner->lvgl_thread))
		return ambient_owner_queue(owner,action,owner->state->last_ms,generation);
	return ambient_owner_action_local(owner,action,generation);
}

static int ambient_owner_queue(
	gui_watch_ambient_lvgl_owner*owner,gui_watch_ambient_input action,
	uint64_t now_ms,uint64_t generation
){
	if(pthread_mutex_lock(&owner->command_lock)!=0){errno=EDEADLK;return -1;}
	if(owner->command_pending){
		(void)pthread_mutex_unlock(&owner->command_lock);
		errno=EBUSY;
		return -1;
	}
	owner->command_pending=true;
	owner->command_action=action;
	owner->command_now_ms=now_ms;
	owner->command_generation=generation;
	(void)pthread_mutex_unlock(&owner->command_lock);
	return 0;
}

int gui_watch_ambient_lvgl_owner_poll(
	gui_watch_ambient_lvgl_owner*owner,uint64_t now_ms
){
	gui_watch_ambient_event event;
	uint64_t generation;
	int result;
	if(!owner||!owner->attached||!owner->state){errno=EINVAL;return -1;}
	if(pthread_mutex_lock(&owner->command_lock)!=0){errno=EDEADLK;return -1;}
	if(owner->command_pending){
		gui_watch_ambient_input action=owner->command_action;
		uint64_t queued_now=owner->command_now_ms;
		uint64_t queued_generation=owner->command_generation;
		owner->command_pending=false;
		(void)pthread_mutex_unlock(&owner->command_lock);
		if(action==GUI_WATCH_AMBIENT_SIGNAL_ENTER)
			owner->state->last_ms=queued_now;
		if(ambient_owner_action_local(owner,action,queued_generation)<0)
			owner->state->inconsistent=true;
	}else (void)pthread_mutex_unlock(&owner->command_lock);
	if(!gui_watch_ambient_active(owner->state)||owner->state->suspended){
		owner->next_deadline_ms=UINT64_MAX;
		return 0;
	}
	if(owner->binding.window&&owner->state->resources.animations_paused)
		(void)aux_lv_window_set_scene_animations_paused(owner->binding.window,true);
	generation=owner->deadline_generation;
	if(generation!=gui_watch_ambient_generation(owner->state)){
		ambient_owner_deadline(owner);
		generation=owner->deadline_generation;
	}
	result=gui_watch_ambient_tick(owner->state,generation,now_ms,&event);
	if(result<0)return -1;
	if(owner->ipc_started&&(event.update||event.moved)){
		(void)gui_watch_ambient_ipc_frame(&owner->ipc,&event);
		(void)gui_watch_ambient_ipc_sync(&owner->ipc);
	}
	ambient_owner_deadline(owner);
	return 0;
}

static int ambient_owner_poll_observer(
	void*opaque,aux_lv_window*window,uint64_t now_ms,uint32_t*next_ms
){
	gui_watch_ambient_lvgl_owner*owner=opaque;
	uint64_t delta;
	(void)window;
	if(!owner||!next_ms){errno=EINVAL;return -1;}
	if(gui_watch_ambient_lvgl_owner_poll(owner,now_ms)<0)return -1;
	if(owner->next_deadline_ms==UINT64_MAX){
		*next_ms=UINT32_MAX;
		return 0;
	}
	delta=owner->next_deadline_ms>now_ms?owner->next_deadline_ms-now_ms:1U;
	*next_ms=delta>UINT32_MAX?UINT32_MAX:(uint32_t)delta;
	return 0;
}

static bool ambient_owner_wake_event(const struct window_event*event){
	if(!event)return false;
	switch(event->type){
	case WINDOW_EVENT_POINTER_BUTTON:
		return event->input.input_value!=0;
	case WINDOW_EVENT_TOUCH_DOWN:
		return true;
	case WINDOW_EVENT_KEYBOARD_KEY:
		return event->input.input_value!=0;
	default:
		return false;
	}
}

static void ambient_owner_input_observer(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	gui_watch_ambient_lvgl_owner*owner=opaque;
	gui_watch_ambient_event result;
	(void)window;
	if(!owner||!owner->attached||!ambient_owner_wake_event(event)||
		!gui_watch_ambient_active(owner->state))return;
	if(gui_watch_ambient_lvgl_owner_signal(
		owner,event->type==WINDOW_EVENT_KEYBOARD_KEY?
		GUI_WATCH_AMBIENT_SIGNAL_KEY:GUI_WATCH_AMBIENT_SIGNAL_TOUCH,&result)<0&&
		errno!=ESTALE&&errno!=EBUSY)owner->state->inconsistent=true;
}

static void ambient_owner_destroy_observer(void*opaque){
	gui_watch_ambient_lvgl_owner*owner=opaque;
	int result;
	if(!owner||!owner->attached)return;
	if(owner->state&&(owner->state->active||owner->state->suspended||
		owner->state->locked||owner->state->force_pending)){
		result=ambient_owner_restore(owner->state);
		if(result<0){
			result=gui_watch_ambient_force_stop(owner->state);
		}
		if(result<0){
			if(owner->ipc_started){
				gui_watch_ambient_ipc_stop(&owner->ipc);
				owner->ipc_started=false;
			}
			ambient_owner_detach_observers(owner,false);
			return;
		}
	}
	if(owner->ipc_started){
		gui_watch_ambient_ipc_stop(&owner->ipc);
		owner->ipc_started=false;
	}
	if(owner->state&&gui_watch_ambient_unbind(owner->state)<0)return;
	ambient_owner_detach_observers(owner,true);
}

static void ambient_owner_retire_observer(void*opaque){
	gui_watch_ambient_lvgl_owner*owner=opaque;
	int result;
	if(!owner||!owner->attached)return;
	if(owner->state&&(owner->state->active||owner->state->suspended||
		owner->state->locked||owner->state->force_pending)){
		result=ambient_owner_restore(owner->state);
		if(result<0){
			result=gui_watch_ambient_force_stop(owner->state);
		}
		if(result<0){
			if(owner->ipc_started){
				gui_watch_ambient_ipc_stop(&owner->ipc);
				owner->ipc_started=false;
			}
			ambient_owner_detach_observers(owner,false);
			return;
		}
	}
	if(owner->ipc_started){
		gui_watch_ambient_ipc_stop(&owner->ipc);
		owner->ipc_started=false;
	}
	if(owner->state&&gui_watch_ambient_unbind(owner->state)<0)return;
	ambient_owner_detach_observers(owner,true);
}

static void ambient_owner_clear_observers(gui_watch_ambient_lvgl_owner*owner){
	if(!owner||!owner->window||!aux_lv_window_alive(owner->window))return;
	(void)aux_lv_window_set_retire_observer(owner->window,NULL,NULL);
	(void)aux_lv_window_set_input_observer(owner->window,NULL,NULL);
	(void)aux_lv_window_set_poll_observer(owner->window,NULL,NULL);
	(void)aux_lv_window_set_destroy_observer(owner->window,NULL,NULL);
}

static int ambient_owner_restore(gui_watch_ambient_state*state){
	gui_watch_ambient_event event;
	uint64_t generation;
	if(!state||(!state->active&&!state->suspended&&!state->locked&&
		!state->force_pending))return 0;
	if(state->force_pending)return gui_watch_ambient_force_stop(state);
	if(state->screen_off||state->suspended){
		generation=gui_watch_ambient_generation(state);
		if(gui_watch_ambient_signal(state,GUI_WATCH_AMBIENT_SIGNAL_SCREEN_ON,
			generation,&event)<0)return -1;
	}
	generation=gui_watch_ambient_generation(state);
	if(state->locked)
		return gui_watch_ambient_signal(state,GUI_WATCH_AMBIENT_SIGNAL_UNLOCK,
			generation,&event);
	if(state->active)return gui_watch_ambient_leave(state,generation);
	return 0;
}

int gui_watch_ambient_lvgl_owner_start(
	gui_watch_ambient_lvgl_owner*owner,gui_watch_ambient_state*state,
	aux_lv_window*window,gui_watch_ambient_draw_fn draw,
	gui_watch_ambient_screen_power_fn screen_power,void*opaque,
	int bus,uid_t authorized_uid
){
	if(!owner||!state||!window||!aux_lv_window_alive(window)){
		errno=EINVAL;
		return -1;
	}
	if(owner->magic==GUI_WATCH_AMBIENT_LVGL_OWNER_MAGIC){
		errno=EBUSY;
		return -1;
	}
	memset(owner,0,sizeof(*owner));
	owner->magic=GUI_WATCH_AMBIENT_LVGL_OWNER_MAGIC;
	owner->lvgl_thread=pthread_self();
	(void)pthread_mutex_init(&owner->command_lock,NULL);
	owner->state=state;
	owner->window=window;
	owner->next_deadline_ms=UINT64_MAX;
	if(gui_watch_ambient_bind_lvgl(
		state,&owner->binding,window,draw,screen_power,opaque)<0)goto fail;
	owner->attached=true;
	if(aux_lv_window_set_retire_observer(window,ambient_owner_retire_observer,owner)<0||
		aux_lv_window_set_input_observer(window,ambient_owner_input_observer,owner)<0||
		aux_lv_window_set_poll_observer(window,ambient_owner_poll_observer,owner)<0||
		aux_lv_window_set_destroy_observer(window,ambient_owner_destroy_observer,owner)<0)
		goto fail;
	if(bus>=0){
		if(gui_watch_ambient_ipc_start(
			&owner->ipc,bus,state,authorized_uid)<0)goto fail;
		owner->ipc_started=true;
		if(gui_watch_ambient_ipc_bind_owner(
			&owner->ipc,owner,
			(int(*)(void*,uint64_t))gui_watch_ambient_lvgl_owner_enter,
			ambient_owner_ipc_action)<0)
			goto fail;
	}
	return 0;
fail:
	{
		int saved=errno;
	if(owner->ipc_started){
		gui_watch_ambient_ipc_stop(&owner->ipc);
		owner->ipc_started=false;
	}
	ambient_owner_clear_observers(owner);
	(void)aux_lv_window_set_retire_observer(window,NULL,NULL);
	(void)gui_watch_ambient_unbind(state);
	(void)pthread_mutex_destroy(&owner->command_lock);
	memset(owner,0,sizeof(*owner));
		errno=saved;
	}
	owner->attached=false;
	owner->magic=0;
	return -1;
}

int gui_watch_ambient_lvgl_owner_enter(
	gui_watch_ambient_lvgl_owner*owner,uint64_t now_ms
){
	if(!owner||owner->magic!=GUI_WATCH_AMBIENT_LVGL_OWNER_MAGIC||
		!owner->attached||!owner->state){errno=EINVAL;return -1;}
	if(!pthread_equal(pthread_self(),owner->lvgl_thread))
		return ambient_owner_queue(owner,GUI_WATCH_AMBIENT_SIGNAL_ENTER,
			now_ms,gui_watch_ambient_generation(owner->state));
	return ambient_owner_enter_local(owner,now_ms);
}

int gui_watch_ambient_lvgl_owner_signal(
	gui_watch_ambient_lvgl_owner*owner,gui_watch_ambient_input signal,
	gui_watch_ambient_event*event
){
	uint64_t generation;
	int result;
	if(!owner||owner->magic!=GUI_WATCH_AMBIENT_LVGL_OWNER_MAGIC||
		!owner->attached||!owner->state||!event){errno=EINVAL;return -1;}
	if(!pthread_equal(pthread_self(),owner->lvgl_thread)){
			if(ambient_owner_queue(owner,signal,0,
				gui_watch_ambient_generation(owner->state))<0)return -1;
		memset(event,0,sizeof(*event));
		return 0;
	}
	generation=gui_watch_ambient_generation(owner->state);
	result=ambient_owner_signal_local(owner,signal,generation,event);
	if(result<0)return -1;
	return 0;
}

int gui_watch_ambient_lvgl_owner_stop(gui_watch_ambient_lvgl_owner*owner){
	int result=0;
	if(!owner)return 0;
	if(owner->attached){
		if(ambient_owner_restore(owner->state)<0)return -1;
		if(owner->ipc_started){
			gui_watch_ambient_ipc_stop(&owner->ipc);
			owner->ipc_started=false;
		}
		ambient_owner_clear_observers(owner);
		if(owner->state&&gui_watch_ambient_unbind(owner->state)<0)result=-1;
		owner->attached=false;
		owner->magic=0;
			(void)pthread_mutex_destroy(&owner->command_lock);
	}else if(owner->magic==GUI_WATCH_AMBIENT_LVGL_OWNER_MAGIC&&owner->state){
		if(ambient_owner_restore(owner->state)<0)return -1;
		if(gui_watch_ambient_unbind(owner->state)<0)return -1;
		owner->state=NULL;
		owner->magic=0;
		(void)pthread_mutex_destroy(&owner->command_lock);
	}
	owner->window=NULL;
	owner->state=NULL;
	return result;
}

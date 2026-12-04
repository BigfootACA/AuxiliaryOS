/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/watch-ambient.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<ipcbus.h>
#include<string.h>
#include<unistd.h>

static bool ambient_policy_valid(const gui_watch_ambient_policy*policy){
	uint64_t inset;
	if(!policy||!policy->width||!policy->height||
		policy->width>INT32_MAX||policy->height>INT32_MAX||
		!policy->scene_width||!policy->scene_height||
		policy->scene_width>INT32_MAX||policy->scene_height>INT32_MAX||
		policy->safe_inset_px>INT32_MAX||
		policy->scene_width>policy->width||policy->scene_height>policy->height||
		policy->update_period_ms<GUI_WATCH_AMBIENT_MIN_UPDATE_MS||
		policy->movement_period_ms<policy->update_period_ms||
		!policy->movement_step_px)return false;
	inset=(uint64_t)policy->safe_inset_px*2U;
	if((uint64_t)policy->width>inset&&
		policy->scene_width>=policy->width-inset)return false;
	if((uint64_t)policy->height>inset&&
		policy->scene_height>=policy->height-inset)return false;
	return inset+(uint64_t)policy->scene_width<=policy->width&&
		inset+(uint64_t)policy->scene_height<=policy->height;
}

static bool ambient_hooks_valid(const gui_watch_ambient_hooks*hooks);

int gui_watch_ambient_bind(gui_watch_ambient_state*state,
	const gui_watch_ambient_hooks*hooks,void*opaque){
	if(!state||!state->initialized||!ambient_hooks_valid(hooks)){
		errno=EINVAL;
		return -1;
	}
	if(state->owner_bound||state->active||state->transitioning){
		errno=EBUSY;
		return -1;
	}
	state->hooks=*hooks;
	state->hooks_opaque=opaque;
	state->owner_bound=true;
	return 0;
}

int gui_watch_ambient_unbind(gui_watch_ambient_state*state){
	if(!state||!state->initialized){errno=EINVAL;return -1;}
	if(state->active||state->suspended||state->locked||state->transitioning){
		errno=EBUSY;
		return -1;
	}
	state->owner_bound=false;
	memset(&state->hooks,0,sizeof(state->hooks));
	state->hooks_opaque=NULL;
	return 0;
}

static uint64_t ambient_deadline(uint64_t now,uint32_t period){
	return now>UINT64_MAX-period?UINT64_MAX:now+period;
}

static bool ambient_hooks_valid(const gui_watch_ambient_hooks*hooks){
	return hooks&&hooks->refresh&&hooks->damage&&hooks->timers&&
		hooks->animations&&hooks->gpu&&hooks->input&&hooks->frame_authority&&
		hooks->cancel_pending_input&&hooks->screen&&hooks->refresh_period&&
		hooks->get_brightness&&hooks->set_brightness&&hooks->panel_power&&
		hooks->render&&hooks->restore_scene;
}

static int ambient_resource_set(
	gui_watch_ambient_state*state,gui_watch_ambient_resources target
){
	gui_watch_ambient_resources before=state->resources;
	int result=0,saved;
	bool panel_prepared=false;
	if(!state->resources.panel_on&&target.panel_on){
		result=state->hooks.panel_power(state->hooks_opaque,true);
		if(result<0)goto rollback;
		state->resources.panel_on=true;
		panel_prepared=true;
	}
#define APPLY_BOOL(_field,_fn) do{ \
	if(state->resources._field!=target._field){ \
		result=state->hooks._fn(state->hooks_opaque,target._field); \
		if(result<0)goto rollback; \
		state->resources._field=target._field; \
	} \
}while(0)
	APPLY_BOOL(refresh_enabled,refresh);
	APPLY_BOOL(damage_skipped,damage);
	APPLY_BOOL(timers_paused,timers);
	APPLY_BOOL(animations_paused,animations);
	APPLY_BOOL(gpu_held,gpu);
	APPLY_BOOL(input_enabled,input);
	APPLY_BOOL(frame_authority,frame_authority);
	APPLY_BOOL(screen_on,screen);
	if(state->resources.refresh_period_ms!=target.refresh_period_ms){
		result=state->hooks.refresh_period(state->hooks_opaque,target.refresh_period_ms);
		if(result<0)goto rollback;
		state->resources.refresh_period_ms=target.refresh_period_ms;
	}
	if(state->resources.brightness!=target.brightness){
		result=state->hooks.set_brightness(state->hooks_opaque,target.brightness);
		if(result<0)goto rollback;
		state->resources.brightness=target.brightness;
	}
	if(!panel_prepared&&state->resources.panel_on!=target.panel_on){
		result=state->hooks.panel_power(state->hooks_opaque,target.panel_on);
		if(result<0)goto rollback;
		state->resources.panel_on=target.panel_on;
	}
#undef APPLY_BOOL
	return 0;
rollback:
	saved=errno;
	if(target.panel_on!=before.panel_on&&
		state->hooks.panel_power(state->hooks_opaque,before.panel_on)<0)
		state->inconsistent=true;
	if(target.brightness!=before.brightness&&
		state->hooks.set_brightness(state->hooks_opaque,before.brightness)<0)
		state->inconsistent=true;
	if(target.refresh_period_ms!=before.refresh_period_ms&&
		state->hooks.refresh_period(state->hooks_opaque,before.refresh_period_ms)<0)
		state->inconsistent=true;
	if(target.screen_on!=before.screen_on&&
		state->hooks.screen(state->hooks_opaque,before.screen_on)<0)
		state->inconsistent=true;
	if(target.frame_authority!=before.frame_authority&&
		state->hooks.frame_authority(state->hooks_opaque,before.frame_authority)<0)
		state->inconsistent=true;
	if(target.input_enabled!=before.input_enabled&&
		state->hooks.input(state->hooks_opaque,before.input_enabled)<0)
		state->inconsistent=true;
	if(target.gpu_held!=before.gpu_held&&
		state->hooks.gpu(state->hooks_opaque,before.gpu_held)<0)
		state->inconsistent=true;
	if(target.animations_paused!=before.animations_paused&&
		state->hooks.animations(state->hooks_opaque,before.animations_paused)<0)
		state->inconsistent=true;
	if(target.timers_paused!=before.timers_paused&&
		state->hooks.timers(state->hooks_opaque,before.timers_paused)<0)
		state->inconsistent=true;
	if(target.damage_skipped!=before.damage_skipped&&
		state->hooks.damage(state->hooks_opaque,before.damage_skipped)<0)
		state->inconsistent=true;
	if(target.refresh_enabled!=before.refresh_enabled&&
		state->hooks.refresh(state->hooks_opaque,before.refresh_enabled)<0)
		state->inconsistent=true;
	state->resources=before;
	errno=saved;
	return -1;
}

static uint64_t ambient_next_generation(gui_watch_ambient_state*state){
	state->generation=state->generation>=(uint64_t)INT64_MAX?1U:state->generation+1U;
	if(!state->generation)state->generation=1U;
	return state->generation;
}

static int32_t ambient_axis(uint32_t range,uint32_t step,uint32_t phase){
	uint64_t span;
	uint64_t distance;
	if(!range)return 0;
	span=(uint64_t)range*2U;
	distance=((uint64_t)phase*step)%span;
	return (int32_t)(distance<=range?distance:span-distance);
}

int gui_watch_ambient_init(
	gui_watch_ambient_state*state,const gui_watch_ambient_policy*policy,uint64_t now_ms
){
	if(!state||!ambient_policy_valid(policy)){errno=EINVAL;return -1;}
	memset(state,0,sizeof(*state));
	state->policy=*policy;
	if(!state->policy.ambient_brightness)
		state->policy.ambient_brightness=GUI_WATCH_AMBIENT_DEFAULT_BRIGHTNESS;
	state->last_ms=now_ms;
	state->next_update_ms=now_ms;
	state->next_movement_ms=now_ms;
	state->x=(int32_t)policy->safe_inset_px;
	state->y=(int32_t)policy->safe_inset_px;
	state->generation=1U;
	state->resources=(gui_watch_ambient_resources){
		.refresh_enabled=true,.gpu_held=true,.input_enabled=true,.screen_on=true,
		.frame_authority=true,.panel_on=true,.refresh_period_ms=16U,
		.brightness=100U,
	};
	state->initialized=true;
	return 0;
}

int gui_watch_ambient_tick(
	gui_watch_ambient_state*state,uint64_t generation,uint64_t now_ms,
	gui_watch_ambient_event*event
){
	const gui_watch_ambient_policy*policy;
	uint64_t old_update,old_movement,old_last;
	uint32_t old_phase;
	int32_t old_x,old_y;
	uint32_t range_x,range_y;
	if(!state||!event||!state->initialized||!state->owner_bound||
		!state->hooks.render){errno=EINVAL;return -1;}
	if(generation!=state->generation){errno=ESTALE;return -1;}
	if(!state->active||state->suspended){errno=ESTALE;return -1;}
	if(now_ms<state->last_ms){errno=ESTALE;return -1;}
	memset(event,0,sizeof(*event));
	event->generation=state->generation;
	old_update=state->next_update_ms;
	old_movement=state->next_movement_ms;
	old_last=state->last_ms;
	old_phase=state->phase;
	old_x=state->x,old_y=state->y;
	policy=&state->policy;
	if(now_ms>=state->next_update_ms){
		event->update=true;
		state->next_update_ms=ambient_deadline(now_ms,policy->update_period_ms);
	}
	if(now_ms>=state->next_movement_ms){
		range_x=policy->width-policy->scene_width-policy->safe_inset_px*2U;
		range_y=policy->height-policy->scene_height-policy->safe_inset_px*2U;
		state->phase++;
		state->x=(int32_t)policy->safe_inset_px+
			ambient_axis(range_x,policy->movement_step_px,state->phase);
		state->y=(int32_t)policy->safe_inset_px+
			ambient_axis(range_y,policy->movement_step_px,state->phase);
		event->moved=true;
		state->next_movement_ms=ambient_deadline(now_ms,policy->movement_period_ms);
	}
	state->last_ms=now_ms;
	event->x=state->x;
	event->y=state->y;
	event->next_update_ms=state->next_update_ms;
	event->next_movement_ms=state->next_movement_ms;
	if(event->update||event->moved){
		if(state->hooks.render(state->hooks_opaque,event,gui_watch_ambient_background_argb())<0){
			int saved=errno;
			state->next_update_ms=old_update;
			state->next_movement_ms=old_movement;
			state->last_ms=old_last;
			state->phase=old_phase;
			state->x=old_x, state->y=old_y;
			errno=saved;
			return -1;
		}
	}
	return 0;
}

uint32_t gui_watch_ambient_background_argb(void){
	return UINT32_C(0xff000000);
}

bool gui_watch_ambient_position_valid(
	const gui_watch_ambient_state*state,int32_t x,int32_t y
){
	const gui_watch_ambient_policy*policy;
	uint64_t max_x,max_y;
	if(!state||!state->initialized)return false;
	policy=&state->policy;
	max_x=(uint64_t)policy->width-policy->scene_width-policy->safe_inset_px;
	max_y=(uint64_t)policy->height-policy->scene_height-policy->safe_inset_px;
	return x>=(int32_t)policy->safe_inset_px&&y>=(int32_t)policy->safe_inset_px&&
		(uint64_t)x<=max_x&&(uint64_t)y<=max_y;
}

int gui_watch_ambient_set_resources(
	gui_watch_ambient_state*state,const gui_watch_ambient_resources*resources
){
	if(!state||!state->initialized||!ambient_hooks_valid(&state->hooks)||
		!resources||state->active||state->locked){
		errno=EINVAL;
		return -1;
	}
	state->resources=*resources;
	state->have_saved=false;
	state->have_screen_saved=false;
	return 0;
}

int gui_watch_ambient_enter(gui_watch_ambient_state*state){
	return gui_watch_ambient_enter_at(state,state?state->last_ms:0);
}

int gui_watch_ambient_enter_at(gui_watch_ambient_state*state,uint64_t now_ms){
	gui_watch_ambient_resources target;
	uint32_t brightness;
	if(!state||!state->initialized||!ambient_hooks_valid(&state->hooks)){
		errno=EINVAL;
		return -1;
	}
	if(state->locked){errno=EBUSY;return -1;}
	if(state->active)return 0;
	if(state->transitioning){errno=EBUSY;return -1;}
	if(!state->resources.screen_on||!state->resources.frame_authority){
		errno=EBUSY;
		return -1;
	}
	state->transitioning=true;
	state->saved_resources=state->resources;
	if(state->hooks.get_brightness(state->hooks_opaque,&brightness)<0){
		state->transitioning=false;
		return -1;
	}
	state->saved_resources.brightness=brightness;
	state->resources.brightness=brightness;
	state->have_saved=true;
	target=state->resources;
	target.refresh_enabled=true;
	target.refresh_period_ms=state->policy.update_period_ms;
	target.damage_skipped=true;
	target.timers_paused=true;
	target.animations_paused=true;
	target.gpu_held=false;
	target.input_enabled=false;
	target.frame_authority=false;
	target.brightness=state->policy.ambient_brightness;
	target.panel_on=true;
	if(ambient_resource_set(state,target)<0){
		state->have_saved=false;
		state->transitioning=false;
		return -1;
	}
	state->active=true;
	state->suspended=false;
	state->screen_off=false;
	state->last_ms=now_ms;
	state->next_update_ms=now_ms;
	state->next_movement_ms=now_ms;
	state->phase=0;
	state->x=(int32_t)state->policy.safe_inset_px;
	state->y=(int32_t)state->policy.safe_inset_px;
	ambient_next_generation(state);
	state->transitioning=false;
	return 0;
}

int gui_watch_ambient_leave(gui_watch_ambient_state*state,uint64_t generation){
	gui_watch_ambient_resources ambient_resources;
	if(!state||!state->initialized||!ambient_hooks_valid(&state->hooks)){
		errno=EINVAL;
		return -1;
	}
	if(generation!=state->generation){errno=ESTALE;return -1;}
	if(state->locked){errno=EACCES;return -1;}
	if(!state->active)return 0;
	if(state->transitioning){errno=EBUSY;return -1;}
	if(state->suspended||state->screen_off){errno=EBUSY;return -1;}
	if(!state->have_saved){errno=EIO;return -1;}
	state->transitioning=true;
	ambient_resources=state->resources;
	if(ambient_resource_set(state,state->saved_resources)<0){
		state->transitioning=false;
		return -1;
	}
	if(state->hooks.restore_scene(state->hooks_opaque)<0){
		int saved=errno;
		(void)ambient_resource_set(state,ambient_resources);
		state->transitioning=false;
		errno=saved;
		return -1;
	}
	state->active=false;
	state->suspended=false;
	state->screen_off=false;
	state->have_saved=false;
	state->have_screen_saved=false;
	ambient_next_generation(state);
	state->transitioning=false;
	return 0;
}

int gui_watch_ambient_force_stop(gui_watch_ambient_state*state){
	gui_watch_ambient_resources target;
	gui_watch_ambient_resources baseline;
	int saved;
	bool resource_failed;
	if(!state||!state->initialized||!ambient_hooks_valid(&state->hooks)){
		errno=EINVAL;
		return -1;
	}
	if(!state->force_pending&&!state->active&&!state->suspended&&!state->locked)return 0;
	if(state->transitioning){errno=EBUSY;return -1;}
	if(state->force_pending){
		state->transitioning=true;
		if(state->hooks.panel_power(state->hooks_opaque,false)<0){
			state->transitioning=false;
			return -1;
		}
		state->resources.panel_on=false;
		state->resources.screen_on=false;
		state->resources.frame_authority=false;
		state->active=false;
		state->locked=false;
		state->suspended=false;
		state->screen_off=true;
		state->have_saved=false;
		state->have_screen_saved=false;
		state->force_pending=false;
		state->transitioning=false;
		ambient_next_generation(state);
		return 0;
	}
	state->inconsistent=false;
	state->transitioning=true;
	baseline=state->have_saved?state->saved_resources:state->resources;
	target=state->resources;
	target.refresh_enabled=baseline.refresh_enabled;
	target.damage_skipped=baseline.damage_skipped;
	target.timers_paused=baseline.timers_paused;
	target.animations_paused=baseline.animations_paused;
	target.gpu_held=baseline.gpu_held;
	target.input_enabled=false;
	target.frame_authority=false;
	target.screen_on=false;
	target.brightness=state->resources.brightness;
	/* Panel power is a final fail-safe operation, outside rollback. */
	target.panel_on=state->resources.panel_on;
	resource_failed=ambient_resource_set(state,target)<0;
	if(resource_failed)state->inconsistent=true;
	if(state->hooks.panel_power(state->hooks_opaque,false)<0){
		saved=errno;
		state->inconsistent=true;
		state->force_pending=true;
		state->transitioning=false;
		errno=saved;
		return -1;
	}
	state->resources.panel_on=false;
	state->resources.screen_on=false;
	state->resources.frame_authority=false;
	if(resource_failed){
		state->screen_off=true;
		state->force_pending=true;
		state->transitioning=false;
		errno=EIO;
		return -1;
	}
	state->active=false;
	state->locked=false;
	state->suspended=false;
	state->screen_off=true;
	state->have_saved=false;
	state->have_screen_saved=false;
	state->force_pending=false;
	state->transitioning=false;
	ambient_next_generation(state);
	return state->inconsistent?-1:0;
}

int gui_watch_ambient_stop(gui_watch_ambient_state*state){
	gui_watch_ambient_resources target;
	if(!state||!state->initialized||!ambient_hooks_valid(&state->hooks)){
		errno=EINVAL;
		return -1;
	}
	if(state->force_pending)return gui_watch_ambient_force_stop(state);
	if(!state->active&&!state->suspended&&!state->locked)return 0;
	if(state->screen_off||state->suspended){
		if(!state->have_saved){errno=EIO;return -1;}
		state->transitioning=true;
		target=state->saved_resources;
		target.input_enabled=false;
		target.frame_authority=false;
		target.screen_on=false;
		target.panel_on=false;
		if(ambient_resource_set(state,target)<0){
			state->transitioning=false;
			return -1;
		}
		state->active=false;
		state->locked=false;
		state->suspended=false;
		state->screen_off=true;
		state->have_saved=false;
		state->have_screen_saved=false;
		state->transitioning=false;
		ambient_next_generation(state);
		return 0;
	}
	if(state->locked)
		return gui_watch_ambient_signal(
			state,GUI_WATCH_AMBIENT_SIGNAL_UNLOCK,state->generation,
			&(gui_watch_ambient_event){0}
		);
	return gui_watch_ambient_leave(state,state->generation);
}

int gui_watch_ambient_signal(
	gui_watch_ambient_state*state,gui_watch_ambient_input signal,uint64_t generation,
	gui_watch_ambient_event*event
){
	gui_watch_ambient_resources target;
	gui_watch_ambient_resources locked_resources;
	if(!state||!event||!state->initialized){errno=EINVAL;return -1;}
	if(state->transitioning){errno=EBUSY;return -1;}
	memset(event,0,sizeof(*event));
	if(generation!=state->generation){errno=ESTALE;return -1;}
	event->generation=state->generation;
	switch(signal){
	case GUI_WATCH_AMBIENT_SIGNAL_SCREEN_OFF:
		if(!state->active&&!state->locked){errno=ESTALE;return -1;}
		if(state->screen_off)return 0;
		state->screen_saved_resources=state->resources;
		state->screen_saved_active=state->active;
		state->screen_saved_locked=state->locked;
		state->have_screen_saved=true;
		state->transitioning=true;
		if(state->hooks.cancel_pending_input(state->hooks_opaque)<0){
			state->have_screen_saved=false;
			state->transitioning=false;
			return -1;
		}
		target=state->resources;
		target.input_enabled=false;
		target.frame_authority=false;
		target.screen_on=false;
		target.panel_on=false;
		if(ambient_resource_set(state,target)<0){
			state->have_screen_saved=false;
			state->transitioning=false;
			return -1;
		}
		state->screen_off=true;
		state->suspended=true;
		ambient_next_generation(state);
		event->generation=state->generation;
		state->transitioning=false;
		return 0;
	case GUI_WATCH_AMBIENT_SIGNAL_SCREEN_ON:
		if(!state->screen_off)return 0;
		if(!state->have_screen_saved){errno=EIO;return -1;}
		state->transitioning=true;
		if(ambient_resource_set(state,state->screen_saved_resources)<0){
			state->transitioning=false;
			return -1;
		}
		state->screen_off=false;
		state->suspended=false;
		state->active=state->screen_saved_active;
		state->locked=state->screen_saved_locked;
		state->have_screen_saved=false;
		if(state->active){
			state->next_update_ms=state->last_ms;
			state->next_movement_ms=state->last_ms;
		}
		ambient_next_generation(state);
		event->generation=state->generation;
		state->transitioning=false;
		return 0;
	case GUI_WATCH_AMBIENT_SIGNAL_TOUCH:
	case GUI_WATCH_AMBIENT_SIGNAL_KEY:
	case GUI_WATCH_AMBIENT_SIGNAL_NOTIFICATION:
		if(!state->active||state->locked||state->screen_off||state->suspended){errno=ESTALE;return -1;}
		if(gui_watch_ambient_leave(state,generation)<0)return -1;
		event->wake=true;
		event->retired=true;
		event->generation=state->generation;
		return 0;
	case GUI_WATCH_AMBIENT_SIGNAL_LOCK:
		if(!state->active||state->screen_off||state->suspended){errno=ESTALE;return -1;}
		if(state->hooks.cancel_pending_input(state->hooks_opaque)<0)return -1;
		state->transitioning=true;
		target=state->resources;
		target.input_enabled=false;
		target.frame_authority=false;
		if(ambient_resource_set(state,target)<0){state->transitioning=false;return -1;}
		state->active=false;
		state->locked=true;
		ambient_next_generation(state);
		event->retired=true;
		event->generation=state->generation;
		state->transitioning=false;
		return 0;
	case GUI_WATCH_AMBIENT_SIGNAL_UNLOCK:
		if(!state->locked||state->screen_off){errno=ESTALE;return -1;}
		if(!state->have_saved){errno=EIO;return -1;}
		state->transitioning=true;
		locked_resources=state->resources;
		if(ambient_resource_set(state,state->saved_resources)<0){state->transitioning=false;return -1;}
		if(state->hooks.restore_scene(state->hooks_opaque)<0){
			int saved=errno;
			(void)ambient_resource_set(state,locked_resources);
			state->transitioning=false;
			errno=saved;
			return -1;
		}
		state->locked=false;
		state->have_saved=false;
		ambient_next_generation(state);
		event->generation=state->generation;
		state->transitioning=false;
		return 0;
	default:errno=EINVAL;return -1;
	}
}

uint64_t gui_watch_ambient_generation(const gui_watch_ambient_state*state){
	return state&&state->initialized?state->generation:0;
}

bool gui_watch_ambient_active(const gui_watch_ambient_state*state){
	return state&&state->initialized&&state->active;
}

static ipcbus_value*ambient_ipc_state_value(const gui_watch_ambient_state*state){
	ipcbus_value*value=ipcbus_value_map();
	if(!value)return NULL;
	ipcbus_value_set(value,"active",ipcbus_value_bool(state->active));
	ipcbus_value_set(value,"locked",ipcbus_value_bool(state->locked));
	ipcbus_value_set(value,"suspended",ipcbus_value_bool(state->suspended));
	ipcbus_value_set(value,"screenOff",ipcbus_value_bool(state->screen_off));
	ipcbus_value_set(value,"x",ipcbus_value_int(state->x));
	ipcbus_value_set(value,"y",ipcbus_value_int(state->y));
	ipcbus_value_set(value,"sceneWidth",ipcbus_value_int(state->policy.scene_width));
	ipcbus_value_set(value,"sceneHeight",ipcbus_value_int(state->policy.scene_height));
	ipcbus_value_set(value,"safeInset",ipcbus_value_int(state->policy.safe_inset_px));
	ipcbus_value_set(value,"surfaceId",ipcbus_value_int(state->surface_id));
	ipcbus_value_set(value,"surfaceBirth",ipcbus_value_int((int64_t)state->surface_birth));
	ipcbus_value_set(value,"generation",ipcbus_value_int((int64_t)state->generation));
	ipcbus_value_set(value,"refresh",ipcbus_value_bool(state->resources.refresh_enabled));
	ipcbus_value_set(value,"damageSkipped",ipcbus_value_bool(state->resources.damage_skipped));
	ipcbus_value_set(value,"timersPaused",ipcbus_value_bool(state->resources.timers_paused));
	ipcbus_value_set(value,"animationsPaused",ipcbus_value_bool(state->resources.animations_paused));
	ipcbus_value_set(value,"gpuHeld",ipcbus_value_bool(state->resources.gpu_held));
	ipcbus_value_set(value,"inputEnabled",ipcbus_value_bool(state->resources.input_enabled));
	ipcbus_value_set(value,"screenOn",ipcbus_value_bool(state->resources.screen_on));
	ipcbus_value_set(value,"frameAuthority",ipcbus_value_bool(state->resources.frame_authority));
	ipcbus_value_set(value,"panelOn",ipcbus_value_bool(state->resources.panel_on));
	ipcbus_value_set(value,"brightness",ipcbus_value_int(state->resources.brightness));
	ipcbus_value_set(value,"refreshPeriodMs",
		ipcbus_value_int(state->resources.refresh_period_ms));
	return value;
}

int gui_watch_ambient_ipc_sync(gui_watch_ambient_ipc*server){
	ipcbus_value*value;
	int result;
	if(!server||server->state_property<0||!server->state){errno=EINVAL;return -1;}
	if(!(value=ambient_ipc_state_value(server->state))){errno=ENOMEM;return -1;}
	result=ipcbus_property_set(server->state_property,value);
	ipcbus_value_free(value);
	return result;
}

int gui_watch_ambient_ipc_bind_owner(
	gui_watch_ambient_ipc*server,void*opaque,
	int (*enter)(void*,uint64_t),
	int (*action)(void*,gui_watch_ambient_input,uint64_t)
){
	if(!server||!server->state||!enter||!action){errno=EINVAL;return -1;}
	server->owner_opaque=opaque;
	server->owner_enter=enter;
	server->owner_action=action;
	return 0;
}

static int32_t ambient_ipc_action(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque,gui_watch_ambient_input action){
	gui_watch_ambient_ipc*server=opaque;
	ipcbus_view view;
	int64_t generation;
	(void)bus;(void)call;
	if(!server||!message||message->uid!=server->authorized_uid)return -EACCES;
	view=message->value.at?ipcbus_view_get(message->value,"generation"):(ipcbus_view){0};
	if(action==GUI_WATCH_AMBIENT_SIGNAL_ENTER){
		if(view.at&&(!ipcbus_view_int(view,&generation)||generation<0||
			(uint64_t)generation!=gui_watch_ambient_generation(server->state)))return -ESTALE;
		if(server->owner_enter){
			if(server->owner_enter(server->owner_opaque,server->state->last_ms)<0)
				return -errno;
			return 0;
		}
		if(gui_watch_ambient_enter(server->state)<0)return -errno;
		return gui_watch_ambient_ipc_sync(server)<0?-errno:0;
	}
	if(action==GUI_WATCH_AMBIENT_SIGNAL_LEAVE){
		if(!view.at||!ipcbus_view_int(view,&generation)||generation<0)return -EINVAL;
		if(server->owner_action)
			return server->owner_action(server->owner_opaque,action,
				(uint64_t)generation)<0?-errno:0;
		if(gui_watch_ambient_leave(server->state,(uint64_t)generation)<0)return -errno;
		return gui_watch_ambient_ipc_sync(server)<0?-errno:0;
	}
	if(action==GUI_WATCH_AMBIENT_SIGNAL_NOTIFICATION&&!view.at)
		generation=(int64_t)gui_watch_ambient_generation(server->state);
	else if(!view.at||!ipcbus_view_int(view,&generation)||generation<0)return -EINVAL;
	if(server->owner_action)
		return server->owner_action(server->owner_opaque,action,
			(uint64_t)generation)<0?-errno:0;
	if(gui_watch_ambient_ipc_signal(server,action,(uint64_t)generation,
		&(gui_watch_ambient_event){0})<0)return -errno;
	return 0;
}

static int32_t ambient_ipc_enter(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque
){
	return ambient_ipc_action(bus,call,message,opaque,GUI_WATCH_AMBIENT_SIGNAL_ENTER);
}

static int32_t ambient_ipc_leave(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque
){
	return ambient_ipc_action(bus,call,message,opaque,GUI_WATCH_AMBIENT_SIGNAL_LEAVE);
}

static int32_t ambient_ipc_wake(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque
){
	return ambient_ipc_action(bus,call,message,opaque,
		GUI_WATCH_AMBIENT_SIGNAL_NOTIFICATION);
}

static int32_t ambient_ipc_screen_off(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque
){
	return ambient_ipc_action(bus,call,message,opaque,
		GUI_WATCH_AMBIENT_SIGNAL_SCREEN_OFF);
}

static int32_t ambient_ipc_screen_on(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque
){
	return ambient_ipc_action(bus,call,message,opaque,
		GUI_WATCH_AMBIENT_SIGNAL_SCREEN_ON);
}

int gui_watch_ambient_ipc_start(
	gui_watch_ambient_ipc*server,int bus,gui_watch_ambient_state*state,uid_t authorized_uid
){
	ipcbus_value*value;
	if(!server||bus<0||!state||!state->initialized){errno=EINVAL;return -1;}
	if(authorized_uid!=geteuid()){errno=EACCES;return -1;}
	memset(server,0,sizeof(*server));
	server->bus=bus;
	server->state_property=server->events_channel=server->enter_method=server->leave_method=-1;
	server->wake_method=server->screen_off_method=server->screen_on_method=-1;
	server->state=state;
	server->authorized_uid=authorized_uid;
	if(!(value=ambient_ipc_state_value(state))){errno=ENOMEM;goto fail;}
	server->state_property=ipcbus_create_property(bus,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_STATE_PROPERTY,IPCBUS_PROP_READONLY,value,NULL,NULL);
	ipcbus_value_free(value);
	if(server->state_property<0)goto fail;
	server->events_channel=ipcbus_create_channel(bus,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_EVENTS_CHANNEL);
	if(server->events_channel<0)goto fail;
	server->enter_method=ipcbus_create_method(bus,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_ENTER_METHOD,ambient_ipc_enter,server);
	if(server->enter_method<0)goto fail;
	server->leave_method=ipcbus_create_method(bus,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_LEAVE_METHOD,ambient_ipc_leave,server);
	if(server->leave_method<0)goto fail;
	server->wake_method=ipcbus_create_method(bus,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_WAKE_METHOD,ambient_ipc_wake,server);
	if(server->wake_method<0)goto fail;
	server->screen_off_method=ipcbus_create_method(bus,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_SCREEN_OFF_METHOD,ambient_ipc_screen_off,server);
	if(server->screen_off_method<0)goto fail;
	server->screen_on_method=ipcbus_create_method(bus,GUI_WATCH_AMBIENT_IPC_PATH,
		GUI_WATCH_AMBIENT_SCREEN_ON_METHOD,ambient_ipc_screen_on,server);
	if(server->screen_on_method<0)goto fail;
	if(ipcbus_chmod(server->state_property,0400)<0||
		ipcbus_chmod(server->events_channel,0400)<0||
		ipcbus_chmod(server->enter_method,0700)<0||
		ipcbus_chmod(server->leave_method,0700)<0||
		ipcbus_chmod(server->wake_method,0700)<0||
		ipcbus_chmod(server->screen_off_method,0700)<0||
		ipcbus_chmod(server->screen_on_method,0700)<0)goto fail;
	return 0;
fail:
	{
		int saved=errno;
		gui_watch_ambient_ipc_stop(server);
		errno=saved;
	}
	return -1;
}

void gui_watch_ambient_ipc_stop(gui_watch_ambient_ipc*server){
	bool pending;
	if(!server)return;
	if(server->state){
		pending=server->state->active||server->state->suspended||
			server->state->locked||server->state->force_pending;
		if(pending){
			if(!server->state->suspended&&!server->state->locked&&
				server->state->active&&
				gui_watch_ambient_leave(server->state,server->state->generation)<0)
				(void)gui_watch_ambient_force_stop(server->state);
			else if(server->state->suspended||server->state->locked||
				server->state->force_pending)
				(void)gui_watch_ambient_force_stop(server->state);
		}
	}
	if(server->leave_method>=0)(void)ipcbus_close(server->leave_method);
	if(server->enter_method>=0)(void)ipcbus_close(server->enter_method);
	if(server->wake_method>=0)(void)ipcbus_close(server->wake_method);
	if(server->screen_off_method>=0)(void)ipcbus_close(server->screen_off_method);
	if(server->screen_on_method>=0)(void)ipcbus_close(server->screen_on_method);
	if(server->events_channel>=0)(void)ipcbus_close(server->events_channel);
	if(server->state_property>=0)(void)ipcbus_close(server->state_property);
	server->leave_method=server->enter_method=server->events_channel=server->state_property=-1;
	server->wake_method=server->screen_off_method=server->screen_on_method=-1;
	server->state=NULL;
}

int gui_watch_ambient_ipc_frame(
	gui_watch_ambient_ipc*server,const gui_watch_ambient_event*event
){
	ipcbus_value*value;
	int result;
	if(!server||server->events_channel<0||!event||!server->state){errno=EINVAL;return -1;}
	if(!server->state->active||server->state->suspended||
		event->generation!=server->state->generation){errno=ESTALE;return -1;}
	if(!(value=ipcbus_value_map())){errno=ENOMEM;return -1;}
	ipcbus_value_set(value,"epoch",ipcbus_value_int((int64_t)event->generation));
	ipcbus_value_set(value,"kind",ipcbus_value_string("frame"));
	ipcbus_value_set(value,"subject",ipcbus_value_string("ambient"));
	ipcbus_value_set(value,"request",ipcbus_value_int(0));
	ipcbus_value_set(value,"update",ipcbus_value_bool(event->update));
	ipcbus_value_set(value,"moved",ipcbus_value_bool(event->moved));
	result=ipcbus_send_channel(server->events_channel,value);
	ipcbus_value_free(value);
	return result;
}

int gui_watch_ambient_ipc_signal(
	gui_watch_ambient_ipc*server,gui_watch_ambient_input signal,uint64_t generation,
	gui_watch_ambient_event*event
){
	const char*kind;
	ipcbus_value*value;
	int result;
	if(!server||!event){errno=EINVAL;return -1;}
	if(gui_watch_ambient_signal(server->state,signal,generation,event)<0)return -1;
	if(gui_watch_ambient_ipc_sync(server)<0)return -1;
	switch(signal){
	case GUI_WATCH_AMBIENT_SIGNAL_TOUCH:
	case GUI_WATCH_AMBIENT_SIGNAL_KEY:
	case GUI_WATCH_AMBIENT_SIGNAL_NOTIFICATION:
		kind="wake";
		break;
	default:
		return 0;
	}
	if(!(value=ipcbus_value_map())){errno=ENOMEM;return -1;}
	ipcbus_value_set(value,"epoch",ipcbus_value_int((int64_t)event->generation));
	ipcbus_value_set(value,"kind",ipcbus_value_string(kind));
	ipcbus_value_set(value,"subject",ipcbus_value_string("ambient"));
	ipcbus_value_set(value,"request",ipcbus_value_int(0));
	result=ipcbus_send_channel(server->events_channel,value);
	ipcbus_value_free(value);
	return result;
}

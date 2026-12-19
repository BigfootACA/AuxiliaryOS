/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handheld-shell.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdint.h>
#include<string.h>

int desktop_shell_handheld_wait_focus(
	const desktop_shell_handheld_focus_wait_ops*ops,void*opaque,
	uint32_t id,uint64_t birth,uint64_t timeout_ms
){
	uint64_t start,deadline;
	if(!ops||!ops->now_ms||!ops->window_state||!ops->wait_event||!id||!birth){
		errno=EINVAL;
		return -1;
	}
	start=ops->now_ms(opaque);
	deadline=UINT64_MAX-start<timeout_ms?UINT64_MAX:start+timeout_ms;
	for(;;){
		bool found=false,focused=false;
		uint64_t now,remaining;
		if(ops->window_state(opaque,id,birth,&found,&focused)<0)return -1;
		if(!found){errno=ENOENT;return -1;}
		if(focused)return 0;
		now=ops->now_ms(opaque);
		if(now>=deadline){errno=ETIMEDOUT;return -1;}
		remaining=deadline-now;
		if(ops->wait_event(opaque,remaining)<0){
			if(errno==EINTR)continue;
			return -1;
		}
	}
}

static bool handheld_profile_valid(desktop_shell_handheld_profile profile){
	return profile<=DESKTOP_SHELL_HANDHELD_PROFILE_PERFORMANCE;
}

static int handheld_event(
	desktop_shell_handheld_event*event,
	uint16_t type,uint16_t code,desktop_shell_handheld_action action,
	int32_t value
){
	if(!event){errno=EINVAL;return -1;}
	*event=(desktop_shell_handheld_event){
		.action=action,
		.type=type,
		.code=code,
		.value=value,
		.pressed=value!=0,
	};
	return 1;
}

int desktop_shell_handheld_pause_validate(
	int lifecycle_result,bool target_gone,bool paused,int32_t owner_pid,
	bool stopped,uint32_t generation,
	desktop_shell_handheld_pause_fn rollback,void*opaque
){
	if(lifecycle_result<0)return -1;
	if(!target_gone&&paused&&owner_pid>0&&stopped)return 0;
	if(!target_gone&&rollback)(void)rollback(opaque,generation+1U?:1U);
	errno=EIO;
	return -1;
}

int desktop_shell_handheld_init(
	desktop_shell_handheld*handheld,uint32_t width,uint32_t height,
	bool gamepad,bool touch_secondary
){
	if(!handheld||!width||!height||width<=height||!gamepad){
		errno=EINVAL;
		return -1;
	}
	*handheld=(desktop_shell_handheld){
		.width=width,
		.height=height,
		.input_generation=1,
		.pause_generation=0,
		.phase=DESKTOP_SHELL_HANDHELD_ACTIVE,
		.requested_profile=DESKTOP_SHELL_HANDHELD_PROFILE_BALANCED,
		.effective_profile=DESKTOP_SHELL_HANDHELD_PROFILE_BALANCED,
		.touch_secondary=touch_secondary,
		.controller_connected=gamepad,
	};
	return 0;
}

bool desktop_shell_handheld_is_fullscreen(
	const desktop_shell_handheld*handheld
){
	return handheld&&handheld->width>handheld->height&&handheld->width&&
		handheld->height;
}

int desktop_shell_handheld_map_input(
	const desktop_shell_handheld*handheld,uint16_t type,uint16_t code,
	int32_t value,desktop_shell_handheld_event*event
){
	if(!handheld||!event){errno=EINVAL;return -1;}
	*event=(desktop_shell_handheld_event){0};
	if(type==EV_KEY){
		if(value<0||value>2){errno=EINVAL;return -1;}
		switch(code){
		case BTN_DPAD_LEFT:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_LEFT,value
		);
		case BTN_DPAD_RIGHT:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_RIGHT,value
		);
		case BTN_DPAD_UP:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_UP,value
		);
		case BTN_DPAD_DOWN:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_DOWN,value
		);
		case BTN_SOUTH:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_ACTIVATE,value
		);
		case BTN_EAST:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_BACK,value
		);
		case BTN_START:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_PAUSE,value
		);
		case BTN_SELECT:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_MENU,value
		);
		case KEY_HOMEPAGE:case KEY_HOME:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_HOME,value
		);
		case KEY_PAUSE:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_PAUSE,value
		);
		case KEY_SLEEP:case KEY_POWER:case KEY_VOLUMEDOWN:case KEY_VOLUMEUP:
			return 0;
		case BTN_TL:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_SHOULDER_LEFT,value
		);
		case BTN_TR:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_SHOULDER_RIGHT,value
		);
		case BTN_TL2:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_TRIGGER_LEFT,value
		);
		case BTN_TR2:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_TRIGGER_RIGHT,value
		);
		case BTN_THUMBL:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_STICK_LEFT,value
		);
		case BTN_THUMBR:return handheld_event(
			event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_STICK_RIGHT,value
		);
		default:return 0;
		}
	}
	if(type==EV_ABS){
		switch(code){
		case ABS_HAT0X:
			if(value<0)return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_LEFT,value
			);
			if(value>0)return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_RIGHT,value
			);
			return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_NONE,value
			);
		case ABS_HAT0Y:
			if(value<0)return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_UP,value
			);
			if(value>0)return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_FOCUS_DOWN,value
			);
			return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_NONE,value
			);
		case ABS_X:case ABS_Y:
			return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_ANALOG,value
			);
		case ABS_RX:case ABS_RY:
			return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_ANALOG,value
			);
		case ABS_Z:
			return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_TRIGGER_LEFT,value
			);
		case ABS_RZ:
			return handheld_event(
				event,type,code,DESKTOP_SHELL_HANDHELD_ACTION_TRIGGER_RIGHT,value
			);
		default:return 0;
		}
	}
	return 0;
}

static int handheld_pause(
	desktop_shell_handheld*handheld,
	desktop_shell_handheld_pause_fn pause,void*opaque
){
	uint32_t generation;
	if(!pause){errno=EINVAL;return -1;}
	generation=handheld->input_generation+1U?:1U;
	if(pause(opaque,generation)<0)return -1;
	handheld->pause_generation=generation;
	handheld->input_generation=generation;
	return 0;
}

int desktop_shell_handheld_pause(
	desktop_shell_handheld*handheld,
	desktop_shell_handheld_pause_fn pause,void*opaque
){
	if(!handheld){errno=EINVAL;return -1;}
	if(handheld->phase==DESKTOP_SHELL_HANDHELD_PAUSED)return 0;
	if(handheld->phase!=DESKTOP_SHELL_HANDHELD_ACTIVE){errno=EBUSY;return -1;}
	if(handheld_pause(handheld,pause,opaque)<0)return -1;
	handheld->phase=DESKTOP_SHELL_HANDHELD_PAUSED;
	return 0;
}

int desktop_shell_handheld_resume(
	desktop_shell_handheld*handheld,
	desktop_shell_handheld_restore_fn restore,void*opaque
){
	uint32_t generation;
	if(!handheld){errno=EINVAL;return -1;}
	if(handheld->phase==DESKTOP_SHELL_HANDHELD_ACTIVE)return 0;
	if(handheld->phase!=DESKTOP_SHELL_HANDHELD_PAUSED){
		errno=EINVAL;
		return -1;
	}
	if(!restore){errno=EINVAL;return -1;}
	generation=handheld->input_generation+1U?:1U;
	if(restore(opaque,generation,handheld->saved_focus,handheld->saved_view)<0)
		return -1;
	handheld->phase=DESKTOP_SHELL_HANDHELD_ACTIVE;
	handheld->input_generation=generation;
	handheld->gesture_generation=handheld->gesture_generation+1U?:1U;
	return 0;
}

int desktop_shell_handheld_save_context(
	desktop_shell_handheld*handheld,uint32_t focus,uint32_t view
){
	if(!handheld){errno=EINVAL;return -1;}
	handheld->saved_focus=focus;
	handheld->saved_view=view;
	return 0;
}

int desktop_shell_handheld_set_controller(
	desktop_shell_handheld*handheld,bool connected
){
	if(!handheld){errno=EINVAL;return -1;}
	if(handheld->controller_connected==connected)return 0;
	handheld->controller_connected=connected;
	handheld->gesture_generation=handheld->gesture_generation+1U?:1U;
	return 0;
}

bool desktop_shell_handheld_is_press_edge(int32_t value){
	return value==1;
}

bool desktop_shell_handheld_is_touch_code(uint16_t type,uint16_t code){
	if(type==EV_KEY)return code==BTN_TOUCH||
		(code>=BTN_TOOL_PEN&&code<=BTN_TOOL_QUINTTAP);
	if(type==EV_ABS)return code==ABS_MT_SLOT||code==ABS_MT_TRACKING_ID||
		code==ABS_MT_POSITION_X||code==ABS_MT_POSITION_Y||
		code==ABS_MT_PRESSURE||code==ABS_MT_TOOL_TYPE;
	return type==EV_SYN;
}

uint32_t desktop_shell_handheld_input_target(
	uint32_t focused_window,uint32_t fallback_window
){
	return focused_window?:fallback_window;
}

int desktop_shell_handheld_cancel_overlay(
	desktop_shell_handheld*handheld
){
	if(!handheld){errno=EINVAL;return -1;}
	if(handheld->phase==DESKTOP_SHELL_HANDHELD_ACTIVE)return 0;
	handheld->phase=DESKTOP_SHELL_HANDHELD_ACTIVE;
	handheld->input_generation=handheld->input_generation+1U?:1U;
	handheld->pause_generation=0;
	handheld->saved_focus=0;
	handheld->saved_view=0;
	handheld->gesture_generation=handheld->gesture_generation+1U?:1U;
	return 0;
}

bool desktop_shell_handheld_shell_gestures_allowed(
	const desktop_shell_handheld*handheld,bool app_focused
){
	return handheld&&handheld->phase==DESKTOP_SHELL_HANDHELD_ACTIVE&&
		!app_focused;
}

bool desktop_shell_handheld_paused_key_allowed(
	const desktop_shell_handheld*handheld,uint16_t code
){
	if(!handheld)return false;
	return handheld->phase!=DESKTOP_SHELL_HANDHELD_PAUSED||
		code==BTN_START||code==KEY_PAUSE;
}

static bool handheld_action_reserved(desktop_shell_handheld_action action){
	switch(action){
	case DESKTOP_SHELL_HANDHELD_ACTION_HOME:
	case DESKTOP_SHELL_HANDHELD_ACTION_MENU:
	case DESKTOP_SHELL_HANDHELD_ACTION_PAUSE:return true;
	default:return false;
	}
}

int desktop_shell_handheld_route_input(
	desktop_shell_handheld*handheld,uint16_t type,uint16_t code,int32_t value,
	bool controller,bool touch,bool app_focused,
	desktop_shell_handheld_route*route,desktop_shell_handheld_event*event
){
	int mapped=0;
	if(!handheld||!route||!event){errno=EINVAL;return -1;}
	*route=DESKTOP_SHELL_HANDHELD_ROUTE_DROP;
	*event=(desktop_shell_handheld_event){
		.type=type,.code=code,.value=value,.pressed=value!=0,
	};
	if(touch){
		if(!handheld->touch_secondary||
			handheld->phase!=DESKTOP_SHELL_HANDHELD_ACTIVE)return 0;
		*route=app_focused?DESKTOP_SHELL_HANDHELD_ROUTE_WINDOW:
			DESKTOP_SHELL_HANDHELD_ROUTE_POINTER;
		return 0;
	}
	if(!controller||!handheld->controller_connected)return 0;
	if(type!=EV_KEY&&type!=EV_ABS&&type!=EV_SYN)return 0;
	if(type==EV_KEY&&(code==KEY_VOLUMEUP||code==KEY_VOLUMEDOWN||
		code==KEY_POWER||code==KEY_SLEEP))return 0;
	mapped=desktop_shell_handheld_map_input(
		handheld,type,code,value,event
	);
	if(mapped<0)return -1;
	if(mapped>0&&handheld_action_reserved(event->action)){
		*route=DESKTOP_SHELL_HANDHELD_ROUTE_SHELL;
		return 0;
	}
	if(handheld->phase!=DESKTOP_SHELL_HANDHELD_ACTIVE)return 0;
	if(app_focused){
		*route=DESKTOP_SHELL_HANDHELD_ROUTE_WINDOW;
		return 0;
	}
	if(mapped>0)*route=DESKTOP_SHELL_HANDHELD_ROUTE_SHELL;
	return 0;
}

int desktop_shell_handheld_set_profile(
	desktop_shell_handheld*handheld,
	desktop_shell_handheld_profile requested,
	desktop_shell_handheld_profile limit
){
	if(!handheld||!handheld_profile_valid(requested)||
		!handheld_profile_valid(limit)){
		errno=EINVAL;
		return -1;
	}
	handheld->requested_profile=requested;
	handheld->effective_profile=requested>limit?limit:requested;
	return 0;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"touchpad.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>

static int touchpad_event_add(
	desktop_shell_touchpad_event*events,size_t capacity,size_t*count,
	uint16_t type,uint16_t code,int32_t value
){
	if(*count>=capacity){errno=EOVERFLOW;return -1;}
	events[(*count)++]=(desktop_shell_touchpad_event){
		.type=type,.code=code,.value=value,
	};
	return 0;
}

static int touchpad_saturated_delta(int64_t*delta,int32_t value,int32_t previous){
	int64_t next;
	if(!delta)return -1;
	next=*delta+(int64_t)value-(int64_t)previous;
	if((value>previous&&next<*delta)||(value<previous&&next>*delta))
		*delta=value>previous?INT64_MAX:INT64_MIN;
	else *delta=next;
	return 0;
}

void desktop_shell_touchpad_init(desktop_shell_touchpad*touchpad){
	if(!touchpad)return;
	*touchpad=(desktop_shell_touchpad){0};
}

int desktop_shell_touchpad_set_enabled(
	desktop_shell_touchpad*touchpad,bool enabled
){
	if(!touchpad){errno=EINVAL;return -1;}
	if(touchpad->enabled==enabled)return 0;
	*touchpad=(desktop_shell_touchpad){.enabled=enabled};
	return 0;
}

int desktop_shell_touchpad_release(
	desktop_shell_touchpad*touchpad,
	desktop_shell_touchpad_event*events,size_t capacity,size_t*count
){
	if(!touchpad||!events||!count){errno=EINVAL;return -1;}
	*count=0;
	if(touchpad->button_down||touchpad->button_frame_pending){
		if(touchpad_event_add(events,capacity,count,EV_KEY,BTN_LEFT,0)<0)return -1;
		if(touchpad_event_add(events,capacity,count,EV_SYN,SYN_REPORT,0)<0)return -1;
	}
	touchpad->enabled=false;
	touchpad->contact=false;
	touchpad->moved=false;
	touchpad->tap_pending=false;
	touchpad->have_x=false;
	touchpad->have_y=false;
	touchpad->dx=0;
	touchpad->dy=0;
	touchpad->button_pending=false;
	touchpad->button_frame_pending=false;
	touchpad->button_frame_down=false;
	return 0;
}

bool desktop_shell_touchpad_enabled(
	const desktop_shell_touchpad*touchpad
){
	return touchpad&&touchpad->enabled;
}

bool desktop_shell_touchpad_route_preserved(bool configured,bool keep_route){
	return configured&&keep_route;
}

int desktop_shell_touchpad_wm_action(
	bool configured,bool wm_up,bool input_open,bool grabbed
){
	if(!configured)return 0;
	if(!wm_up)return -1;
	return input_open&&!grabbed?1:0;
}

int desktop_shell_touchpad_lock_action(
	bool configured,bool locking,bool input_open,bool grabbed
){
	if(!configured)return 0;
	if(locking)return grabbed?-1:0;
	return input_open&&!grabbed?1:0;
}

bool desktop_shell_touchpad_retry_due(
	bool configured,bool wm_up,bool input_open,bool grabbed,
	uint64_t now,uint64_t retry_after
){
	return configured&&wm_up&&input_open&&!grabbed&&now>=retry_after;
}

bool desktop_shell_touchpad_escape_key(uint16_t code,int32_t value){
	return value==1&&(code==KEY_ESC||code==KEY_BACK);
}

int desktop_shell_touchpad_feed(
	desktop_shell_touchpad*touchpad,const struct input_event*input,
	desktop_shell_touchpad_event*events,size_t capacity,size_t*count
){
	bool relevant=false;
	if(!touchpad||!input||!events||!count){errno=EINVAL;return -1;}
	*count=0;
	if(!touchpad->enabled)return 0;
	if(input->type==EV_ABS){
		switch(input->code){
		case ABS_MT_SLOT:
			if(input->value<0){errno=EINVAL;return -1;}
			touchpad->slot=(uint32_t)input->value;
			relevant=true;
			break;
		case ABS_MT_TRACKING_ID:
			relevant=true;
			if(touchpad->slot!=0)break;
			if(input->value>=0){
				touchpad->contact=true;
				touchpad->moved=false;
				touchpad->have_x=false;
				touchpad->have_y=false;
				touchpad->dx=0;
				touchpad->dy=0;
			}else{
				if(touchpad->contact&&!touchpad->moved&&!touchpad->button_down)
					touchpad->tap_pending=true;
				touchpad->contact=false;
			}
			break;
		case ABS_MT_POSITION_X:
		case ABS_X:
			relevant=true;
			if(!touchpad->contact||touchpad->slot!=0)break;
			if(touchpad->have_x)touchpad_saturated_delta(
				&touchpad->dx,input->value,touchpad->x
			);
			if(touchpad->dx)touchpad->moved=true;
			touchpad->x=input->value;
			touchpad->have_x=true;
			break;
		case ABS_MT_POSITION_Y:
		case ABS_Y:
			relevant=true;
			if(!touchpad->contact||touchpad->slot!=0)break;
			if(touchpad->have_y)touchpad_saturated_delta(
				&touchpad->dy,input->value,touchpad->y
			);
			if(touchpad->dy)touchpad->moved=true;
			touchpad->y=input->value;
			touchpad->have_y=true;
			break;
		default:relevant=true;break;
		}
	}else if(input->type==EV_KEY&&input->code==BTN_TOUCH){
		relevant=true;
		if(input->value<0||input->value>2){errno=EINVAL;return -1;}
		if(input->value){
			touchpad->contact=true;
			touchpad->moved=false;
			touchpad->have_x=false;
			touchpad->have_y=false;
			touchpad->dx=0;
			touchpad->dy=0;
		}else{
			if(touchpad->contact&&!touchpad->moved&&!touchpad->button_down)
				touchpad->tap_pending=true;
			touchpad->contact=false;
		}
	}else if(input->type==EV_KEY&&input->code==BTN_LEFT){
		relevant=true;
		if(input->value<0||input->value>1){errno=EINVAL;return -1;}
		touchpad->button_pending=input->value!=0;
	}else if(input->type==EV_KEY&&
		input->code>=BTN_TOOL_PEN&&input->code<=BTN_TOOL_QUADTAP){
		relevant=true;
	}else if(input->type==EV_SYN&&input->code==SYN_DROPPED){
		relevant=true;
		touchpad->contact=false;
		touchpad->moved=false;
		touchpad->have_x=false;
		touchpad->have_y=false;
		touchpad->dx=0;
		touchpad->dy=0;
		touchpad->button_pending=false;
		touchpad->tap_pending=false;
		if(touchpad->button_down){
			if(touchpad_event_add(events,capacity,count,EV_KEY,BTN_LEFT,0)<0)return -1;
			if(touchpad_event_add(events,capacity,count,EV_SYN,SYN_REPORT,0)<0)return -1;
		}
	}else if(input->type==EV_SYN&&input->code==SYN_REPORT){
		relevant=true;
		if(touchpad->dx){
			int64_t value=touchpad->dx;
			if(value>INT32_MAX)value=INT32_MAX;
			if(value<INT32_MIN)value=INT32_MIN;
			if(touchpad_event_add(events,capacity,count,EV_REL,REL_X,(int32_t)value)<0)return -1;
		}
		if(touchpad->dy){
			int64_t value=touchpad->dy;
			if(value>INT32_MAX)value=INT32_MAX;
			if(value<INT32_MIN)value=INT32_MIN;
			if(touchpad_event_add(events,capacity,count,EV_REL,REL_Y,(int32_t)value)<0)return -1;
		}
		if(touchpad->button_pending!=touchpad->button_down){
			if(touchpad_event_add(
				events,capacity,count,EV_KEY,BTN_LEFT,
				touchpad->button_pending?1:0
			)<0)return -1;
		}
		if(touchpad->tap_pending){
			if(touchpad_event_add(events,capacity,count,EV_KEY,BTN_LEFT,1)<0||
				touchpad_event_add(events,capacity,count,EV_KEY,BTN_LEFT,0)<0)
				return -1;
			touchpad->tap_pending=false;
		}
		if(*count&&touchpad_event_add(events,capacity,count,EV_SYN,SYN_REPORT,0)<0)
			return -1;
		touchpad->dx=0;
		touchpad->dy=0;
	}
	return relevant?1:0;
}

void desktop_shell_touchpad_event_sent(
	desktop_shell_touchpad*touchpad,const desktop_shell_touchpad_event*event
){
	if(!touchpad||!event)return;
	if(event->type==EV_KEY&&event->code==BTN_LEFT){
		if(event->value==0||event->value==1){
			touchpad->button_frame_pending=true;
			touchpad->button_frame_down=event->value!=0;
		}
	}else if(event->type==EV_SYN&&event->code==SYN_REPORT&&
		touchpad->button_frame_pending){
		touchpad->button_down=touchpad->button_frame_down;
		touchpad->button_frame_pending=false;
	}
}

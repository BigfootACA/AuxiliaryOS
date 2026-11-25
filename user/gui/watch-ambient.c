/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/watch-ambient.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<string.h>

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
	return inset+(uint64_t)policy->scene_width<=policy->width&&
		inset+(uint64_t)policy->scene_height<=policy->height;
}

static uint64_t ambient_deadline(uint64_t now,uint32_t period){
	return now>UINT64_MAX-period?UINT64_MAX:now+period;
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
	state->last_ms=now_ms;
	state->next_update_ms=now_ms;
	state->next_movement_ms=now_ms;
	state->x=(int32_t)policy->safe_inset_px;
	state->y=(int32_t)policy->safe_inset_px;
	state->initialized=true;
	return 0;
}

int gui_watch_ambient_tick(
	gui_watch_ambient_state*state,uint64_t now_ms,gui_watch_ambient_event*event
){
	const gui_watch_ambient_policy*policy;
	uint32_t range_x,range_y;
	if(!state||!event||!state->initialized){errno=EINVAL;return -1;}
	if(now_ms<state->last_ms){errno=ESTALE;return -1;}
	memset(event,0,sizeof(*event));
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

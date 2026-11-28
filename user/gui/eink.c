/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/eink.h>
#include<errno.h>

int gui_eink_output_init(
	gui_eink_output*output,uint32_t width,uint32_t height,bool capable
){
	if(!output||gui_eink_policy_init(&output->policy,width,height)<0)return -1;
	*output=(gui_eink_output){
		.policy=output->policy,
		.generation=1,
		.capable=capable,
		.waveform=0,
		.temperature_millidegrees=25000,
	};
	return 0;
}

int gui_eink_policy_init(
	gui_eink_policy*policy,uint32_t width,uint32_t height
){
	if(!policy||!width||!height){errno=EINVAL;return -1;}
	*policy=(gui_eink_policy){
		.width=width,.height=height,
		.refresh_hz=GUI_EINK_DEFAULT_REFRESH_HZ,
		.partial_limit=GUI_EINK_DEFAULT_PARTIAL_LIMIT,
		.update_ms=GUI_EINK_DEFAULT_UPDATE_MS,
		.animations=false,
	};
	return 0;
}

bool gui_eink_full_refresh_due(
	const gui_eink_policy*policy,const gui_eink_state*state
){
	return policy&&state&&policy->partial_limit&&
		state->partial_updates>=policy->partial_limit;
}

static int gui_eink_validate_damage(
	const gui_eink_policy*policy,int32_t x,int32_t y,
	uint32_t width,uint32_t height,bool full
){
	if(!policy||!width||!height||x<0||y<0||
		(uint32_t)x>policy->width||(uint32_t)y>policy->height||
		width>policy->width-(uint32_t)x||height>policy->height-(uint32_t)y)
		return -EINVAL;
	if(full&&(x||y||width!=policy->width||height!=policy->height))return -EINVAL;
	return 0;
}

static int gui_eink_period(const gui_eink_policy*policy,uint64_t*period){
	uint64_t hz;
	if(!policy||!period||!policy->width||!policy->height||
		!policy->refresh_hz||!policy->update_ms){errno=EINVAL;return -1;}
	hz=policy->refresh_hz;
	*period=(1000ULL+hz-1ULL)/hz;
	return 0;
}

static int gui_eink_present_validate(
	const gui_eink_policy*policy,const gui_eink_state*state,bool full,
	uint64_t frame,uint64_t now_ms
){
	uint64_t period;
	if(!policy||!state||!frame){errno=EINVAL;return -1;}
	if(full&&gui_eink_validate_damage(
		policy,0,0,policy->width,policy->height,true
	)<0){
		errno=EINVAL;
		return -1;
	}
	if(!full&&gui_eink_full_refresh_due(policy,state)){errno=EAGAIN;return -1;}
	if(state->pending){errno=ESTALE;return -1;}
	if(frame<=state->submitted){errno=ESTALE;return -1;}
	if(gui_eink_period(policy,&period)<0)return -1;
	if(state->submitted){
		if(now_ms<state->last_complete_ms){errno=ESTALE;return -1;}
		if(now_ms-state->last_complete_ms<period){errno=EAGAIN;return -1;}
	}
	return 0;
}

int gui_eink_begin(
	const gui_eink_policy*policy,gui_eink_state*state,
	int32_t x,int32_t y,uint32_t width,uint32_t height,bool full,
	uint64_t frame,uint64_t now_ms
){
	uint64_t period;
	if(!policy||!state||!frame||!policy->refresh_hz||!policy->update_ms){errno=EINVAL;return -1;}
	if(gui_eink_validate_damage(policy,x,y,width,height,full)<0){errno=EINVAL;return -1;}
	if(state->pending){errno=EBUSY;return -1;}
	if(frame<=state->submitted){errno=ESTALE;return -1;}
	if(!full&&gui_eink_full_refresh_due(policy,state)){errno=EAGAIN;return -1;}
	if(gui_eink_period(policy,&period)<0)return -1;
	if(state->submitted){
		if(now_ms<state->last_complete_ms){errno=ESTALE;return -1;}
		if(now_ms-state->last_complete_ms<period){errno=EAGAIN;return -1;}
	}
	if(now_ms>UINT64_MAX-policy->update_ms){errno=EOVERFLOW;return -1;}
	state->submitted=frame;
	state->complete_ms=now_ms+policy->update_ms;
	state->pending=true;
	state->pending_full=full;
	return 0;
}

int gui_eink_complete(
	const gui_eink_policy*policy,gui_eink_state*state,uint64_t now_ms
){
	if(!policy||!state){errno=EINVAL;return -1;}
	if(!state->pending){errno=ENOENT;return -1;}
	if(now_ms<state->complete_ms){errno=EAGAIN;return -1;}
	if(now_ms<state->last_complete_ms){errno=ESTALE;return -1;}
	state->completed=state->submitted;
	state->pending_cookie=0;
	state->pending_generation=0;
	state->last_complete_ms=now_ms;
	state->pending=false;
	if(state->pending_full)state->partial_updates=0,state->full_updates++;
	else state->partial_updates++;
	state->pending_full=false;
	return 0;
}

int gui_eink_complete_event(
	const gui_eink_policy*policy,gui_eink_state*state,bool full,uint64_t now_ms
){
	if(!policy||!state){errno=EINVAL;return -1;}
	if(!state->pending){errno=ENOENT;return -1;}
	if(now_ms<state->last_complete_ms){errno=ESTALE;return -1;}
	state->pending_full=state->pending_full||full;
	state->completed=state->submitted;
	state->pending_cookie=0;
	state->pending_generation=0;
	state->last_complete_ms=now_ms;
	state->pending=false;
	if(state->pending_full)state->partial_updates=0,state->full_updates++;
	else state->partial_updates++;
	state->pending_full=false;
	return 0;
}

int gui_eink_note_present(
	const gui_eink_policy*policy,gui_eink_state*state,bool full,
	uint64_t frame,uint64_t now_ms
){
	if(gui_eink_present_validate(policy,state,full,frame,now_ms)<0)return -1;
	state->submitted=frame,state->completed=frame;
	state->last_complete_ms=now_ms;
	if(full)state->partial_updates=0,state->full_updates++;
	else state->partial_updates++;
	return 0;
}

int gui_eink_can_present(
	const gui_eink_policy*policy,const gui_eink_state*state,bool full,
	uint64_t frame,uint64_t now_ms
){
	return gui_eink_present_validate(policy,state,full,frame,now_ms);
}

int gui_eink_cancel(
	const gui_eink_policy*policy,gui_eink_state*state
){
	if(!policy||!state){errno=EINVAL;return -1;}
	if(state->pending)state->submitted=state->completed;
	state->pending_cookie=0;
	state->pending_generation=0;
	state->complete_ms=0;
	state->pending=false;
	state->pending_full=false;
	return 0;
}

int gui_eink_merge(
	const gui_eink_policy*policy,gui_eink_state*state
){
	return gui_eink_cancel(policy,state);
}

int gui_eink_retire(
	const gui_eink_policy*policy,gui_eink_state*state
){
	if(!policy||!state){errno=EINVAL;return -1;}
	*state=(gui_eink_state){0};
	return 0;
}

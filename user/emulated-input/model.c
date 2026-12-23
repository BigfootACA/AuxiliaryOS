/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"emulated-input.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<string.h>

struct modifier_key{
	uint32_t modifier;
	uint16_t code;
};

static const struct modifier_key modifier_keys[]={
	{EMULATED_INPUT_CTRL,KEY_LEFTCTRL},
	{EMULATED_INPUT_SHIFT,KEY_LEFTSHIFT},
	{EMULATED_INPUT_ALT,KEY_LEFTALT},
	{EMULATED_INPUT_SUPER,KEY_LEFTMETA},
};

static uint16_t modifier_code(uint32_t modifier){
	for(size_t index=0;index<sizeof(modifier_keys)/sizeof(modifier_keys[0]);index++)
		if(modifier_keys[index].modifier==modifier)return modifier_keys[index].code;
	return 0;
}

static int emit(emulated_input_model*model,const emulated_input_event*events,
	size_t count){
	int r;
	if(!model||!model->send||!events||!count){
		errno=EINVAL;
		return -1;
	}
	if((r=model->send(model->opaque,events,count))>=0)return 0;
	if(r>0)errno=r;
	return -1;
}

void emulated_input_model_init(emulated_input_model*model,
	emulated_input_send_fn send,void*opaque){
	if(!model)return;
	*model=(emulated_input_model){.send=send,.opaque=opaque};
}

bool emulated_input_model_modifier_active(
	const emulated_input_model*model,uint32_t modifier){
	return model&&(model->modifiers&modifier)==modifier;
}

int emulated_input_model_set_modifier(emulated_input_model*model,
	uint32_t modifier,bool pressed){
	emulated_input_event events[2];
	uint16_t code;
	bool active;
	if(!model||!modifier||(modifier&(modifier-1U))){
		errno=EINVAL;
		return -1;
	}
	if(!(code=modifier_code(modifier))){
		errno=EINVAL;
		return -1;
	}
	active=(model->modifiers&modifier)!=0;
	if(active==pressed)return 0;
	events[0]=(emulated_input_event){EV_KEY,code,pressed?1:0};
	events[1]=(emulated_input_event){EV_SYN,SYN_REPORT,0};
	if(emit(model,events,2)<0)return -1;
	if(pressed)model->modifiers|=modifier;
	else model->modifiers&=~modifier;
	return 0;
}

int emulated_input_model_press_key(emulated_input_model*model,uint16_t code){
	emulated_input_event events[4];
	if(!model||code>KEY_MAX){
		errno=EINVAL;
		return -1;
	}
	events[0]=(emulated_input_event){EV_KEY,code,1};
	events[1]=(emulated_input_event){EV_SYN,SYN_REPORT,0};
	events[2]=(emulated_input_event){EV_KEY,code,0};
	events[3]=(emulated_input_event){EV_SYN,SYN_REPORT,0};
	return emit(model,events,4);
}

int emulated_input_model_release_modifiers(emulated_input_model*model){
	emulated_input_event events[EMULATED_INPUT_FRAME_MAX];
	size_t count=0;
	if(!model){
		errno=EINVAL;
		return -1;
	}
	for(size_t index=0;index<sizeof(modifier_keys)/sizeof(modifier_keys[0]);index++)
		if(model->modifiers&modifier_keys[index].modifier)
			events[count++]=(emulated_input_event){EV_KEY,
				modifier_keys[index].code,0};
	if(!count)return 0;
	events[count++]=(emulated_input_event){EV_SYN,SYN_REPORT,0};
	if(emit(model,events,count)<0)return -1;
	model->modifiers=0;
	return 0;
}

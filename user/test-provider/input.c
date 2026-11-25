// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<linux/input.h>
#include<string.h>
#include"provider.h"
#include"../window-manager/test-provider.h"

#define TEST_TOUCH_SLOTS 10
#define TEST_INPUT_EVENTS 64

struct test_input_event{
	uint16_t type,code;
	int32_t value;
};

struct input_provider{
	int32_t tracking[TEST_TOUCH_SLOTS];
	int32_t axes[ABS_HAT0Y+1];
	bool keys[KEY_MAX+1];
	unsigned slot;
	uint32_t focus,output;
	uint64_t reports,cancellations;
	size_t count;
	struct test_input_event events[TEST_INPUT_EVENTS];
};

static bool owned_output(struct test_provider*provider,uint32_t output){
	for(size_t index=0;index<provider->output_count;index++)
		if(provider->outputs[index]==output)return true;
	return false;
}

static int input_configure(struct test_provider*provider,ipcbus_view args){
	struct input_provider*state=provider->data;
	(void)args;
	memset(state,0,sizeof(*state));
	for(size_t index=0;index<TEST_TOUCH_SLOTS;index++)state->tracking[index]=-1;
	state->focus=provider->outputs[0];
	state->output=provider->outputs[0];
	return 1;
}

static bool cec_key(uint16_t code){
	return code==KEY_UP||code==KEY_DOWN||code==KEY_LEFT||code==KEY_RIGHT||code==KEY_ENTER||code==KEY_BACK;
}

static int input_abs(struct input_provider*state,uint16_t code,int32_t value){
	if(code==ABS_X||code==ABS_Y||code==ABS_RX||code==ABS_RY){
		if(value<-32768||value>32767)return -ERANGE;
		state->axes[code]=value;
		return 0;
	}
	if(code==ABS_Z||code==ABS_RZ){
		if(value<0||value>255)return -ERANGE;
		state->axes[code]=value;
		return 0;
	}
	if(code==ABS_HAT0X||code==ABS_HAT0Y){
		if(value<-1||value>1)return -ERANGE;
		state->axes[code]=value;
		return 0;
	}
	if(code==ABS_MT_SLOT){
		if(value<0||value>=TEST_TOUCH_SLOTS)return -ERANGE;
		state->slot=(unsigned)value;
		return 0;
	}
	if(code==ABS_MT_TRACKING_ID){
		if(value<-1)return -ERANGE;
		if(value>=0){
			if(state->tracking[state->slot]>=0)return -EBUSY;
			for(size_t index=0;index<TEST_TOUCH_SLOTS;index++)
				if(state->tracking[index]==value)return -EEXIST;
		}
		state->tracking[state->slot]=value;
		return 0;
	}
	if(code==ABS_MT_POSITION_X||code==ABS_MT_POSITION_Y){
		if(state->tracking[state->slot]<0)return -EINVAL;
		return value>=0&&value<4096?0:-ERANGE;
	}
	return -ENOTSUP;
}

static bool input_gamepad_key(uint16_t code){
	return (code>=BTN_GAMEPAD&&code<=BTN_THUMBR)||
		(code>=BTN_DPAD_UP&&code<=BTN_DPAD_RIGHT)||
		code==BTN_START||code==BTN_SELECT;
}

static void input_cancel(struct input_provider*state){
	state->count=0;
	for(unsigned code=0;code<=KEY_MAX;code++){
		if(!state->keys[code])continue;
		state->events[state->count++]=(struct test_input_event){EV_KEY,(uint16_t)code,0};
		state->keys[code]=false;
	}
	for(unsigned code=0;code<=ABS_HAT0Y;code++){
		if(!state->axes[code])continue;
		state->events[state->count++]=(struct test_input_event){EV_ABS,(uint16_t)code,0};
		state->axes[code]=0;
	}
	for(size_t index=0;index<TEST_TOUCH_SLOTS;index++){
		if(state->tracking[index]<0)continue;
		state->events[state->count++]=(struct test_input_event){EV_ABS,ABS_MT_SLOT,(int32_t)index};
		state->events[state->count++]=(struct test_input_event){EV_ABS,ABS_MT_TRACKING_ID,-1};
		state->tracking[index]=-1;
	}
	if(state->count){
		state->events[state->count++]=(struct test_input_event){EV_SYN,SYN_REPORT,0};
		state->reports++;
		state->cancellations++;
	}
}

static int input_inject(struct test_provider*provider,ipcbus_view args){
	struct input_provider*state=provider->data,next=*state;
	ipcbus_view events=ipcbus_view_get(args,"events");
	int64_t output,seat,type,code,value;
	int result;
	if(!test_provider_integer(args,"output",0,UINT32_MAX,&output)||
		!test_provider_integer(args,"seat",0,UINT32_MAX,&seat))return -EINVAL;
	if((uint32_t)seat!=provider->seat||!owned_output(provider,(uint32_t)output))return -EACCES;
	if(test_provider_string(args,"event","focus")){
		if(state->focus==(uint32_t)output)return 0;
		input_cancel(&next);
		next.focus=(uint32_t)output;
		*state=next;
		return 1;
	}
	if(test_provider_string(args,"event","cancel")){
		input_cancel(&next);
		if(!next.count)return 0;
		*state=next;
		return 1;
	}
	if(!test_provider_string(args,"event","report")||ipcbus_view_type(events)!=IPCBUS_TYPE_ARRAY)return -EINVAL;
	next.count=ipcbus_view_count(events);
	if(!next.count||next.count>TEST_INPUT_EVENTS)return -E2BIG;
	next.output=(uint32_t)output;
	for(size_t index=0;index<next.count;index++){
		ipcbus_view event=ipcbus_view_at(events,index);
		if(!test_provider_integer(event,"type",0,UINT16_MAX,&type)||
			!test_provider_integer(event,"code",0,UINT16_MAX,&code)||
			!test_provider_integer(event,"value",INT32_MIN,INT32_MAX,&value))return -EINVAL;
		if(type==EV_ABS){
			if((result=input_abs(&next,(uint16_t)code,(int32_t)value)))return result;
		}else if(type==EV_KEY){
			if(value<0||value>1)return -ERANGE;
			if(cec_key((uint16_t)code)){
				if((uint32_t)output!=state->focus)return -EACCES;
			}else if(!input_gamepad_key((uint16_t)code))return -ENOTSUP;
			next.keys[code]=value!=0;
		}else if(type!=EV_SYN||code!=SYN_REPORT||value)return -ENOTSUP;
		else if(index+1!=next.count)return -EINVAL;
		next.events[index]=(struct test_input_event){(uint16_t)type,(uint16_t)code,(int32_t)value};
	}
	if(next.events[next.count-1].type!=EV_SYN)return -EINVAL;
	if((uint32_t)output!=state->output){
		for(size_t index=0;index<TEST_TOUCH_SLOTS;index++)if(state->tracking[index]>=0)return -EBUSY;
		for(unsigned index=0;index<=KEY_MAX;index++)if(state->keys[index])return -EBUSY;
		for(unsigned index=0;index<=ABS_HAT0Y;index++)if(state->axes[index])return -EBUSY;
	}
	next.reports++;
	*state=next;
	return 1;
}

static void input_write(struct test_provider*provider,ipcbus_writer*writer){
	struct input_provider*state=provider->data;
	test_provider_int(writer,"focusOutput",state->focus);
	test_provider_int(writer,"output",state->output);
	test_provider_int(writer,"reports",(int64_t)state->reports);
	test_provider_int(writer,"cancellations",(int64_t)state->cancellations);
	ipcbus_write_key(writer,"trackingIds");
	ipcbus_write_array_begin(writer);
	for(size_t index=0;index<TEST_TOUCH_SLOTS;index++)
		ipcbus_write_int(writer,provider->output_count?state->tracking[index]:-1);
	ipcbus_write_array_end(writer);
	ipcbus_write_key(writer,"events");
	ipcbus_write_array_begin(writer);
	for(size_t index=0;index<state->count;index++){
		struct test_input_event*event=&state->events[index];
		ipcbus_write_map_begin(writer);
		test_provider_int(writer,"type",event->type);
		test_provider_int(writer,"code",event->code);
		test_provider_int(writer,"value",event->value);
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);
}

static void input_revoke(struct test_provider*provider){
	input_cancel(provider->data);
}

static int input_register(struct test_provider*provider,ipcbus_method_cb callback){
	return wm_test_provider_register(provider->bus,provider->run,callback,provider);
}

static const struct test_provider_ops input_ops={
	.name="input",.size=sizeof(struct input_provider),
	.configure=input_configure,.inject=input_inject,.write=input_write,.revoke=input_revoke,
	.register_input=input_register,
};
USER_INITDATA(test_input,USER_INITDATA_TEST_PROVIDER,&input_ops);

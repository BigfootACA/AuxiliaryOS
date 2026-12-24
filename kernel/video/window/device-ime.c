/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<limits.h>
#include<string.h>
#include"device-private.h"
#include"seat-private.h"

enum window_input_action{INJECT_KEY,IME_ARM,IME_DISARM,IME_KEY};

struct window_input_request{
	enum window_input_action action;
	uint64_t focus_serial,field,generation;
	uint32_t id,overlay,code;
	bool pressed,shift;
};

static int window_ime_positive(window_request*request,const char*name,uint64_t*value){
	int r=window_arg_uint(request,name,INT64_MAX,value);
	if(!r&&!*value)return EINVAL;
	return window_arg_require(r);
}

static bool window_ime_code_valid(uint32_t code,bool shift){
	if((code>=KEY_1&&code<=KEY_0)||(code>=KEY_Q&&code<=KEY_P)||
		(code>=KEY_A&&code<=KEY_L)||(code>=KEY_Z&&code<=KEY_M))return true;
	switch(code){
		case KEY_SPACE:case KEY_MINUS:case KEY_EQUAL:case KEY_LEFTBRACE:case KEY_RIGHTBRACE:
		case KEY_BACKSLASH:case KEY_SEMICOLON:case KEY_APOSTROPHE:case KEY_GRAVE:
		case KEY_COMMA:case KEY_DOT:case KEY_SLASH:return true;
		case KEY_BACKSPACE:case KEY_ENTER:case KEY_LEFT:case KEY_RIGHT:return !shift;
		default:return false;
	}
}

static int window_ime_parse(window_request*request,const char*action,struct window_input_request*input){
	size_t count=ipcbus_view_count(request->args);
	char route[12];
	bool ready;
	int r;
	if(!input->id||input->id==WINDOW_UAPI_ID_AUTO)return EINVAL;
	if(!strcmp(action,"injectKey")){
		input->action=INJECT_KEY;
		if((r=window_ime_positive(request,"focusSerial",&input->focus_serial))||
			(r=window_arg_require(window_arg_u32(request,"code",&input->code)))||
			(r=window_arg_require(window_arg_bool(request,"pressed",&input->pressed))))return r;
		return input->code<=UINT16_MAX?0:EINVAL;
	}
	if(ipcbus_view_size(request->args)>1024)return EMSGSIZE;
	if(ipcbus_kcall_nfiles(request->call))return EINVAL;
	if((r=window_ime_positive(request,"generation",&input->generation)))return r;
	if(!strcmp(action,"imeDisarm")){
		input->action=IME_DISARM;
		return count==4?0:EINVAL;
	}
	if((r=window_ime_positive(request,"focusSerial",&input->focus_serial))||
		(r=window_ime_positive(request,"field",&input->field)))return r;
	if(!strcmp(action,"imeArm")){
		input->action=IME_ARM;
		if(count!=9||window_arg_u32(request,"overlay",&input->overlay)||
			window_arg_bool(request,"ready",&ready)||window_arg_string(request,"route",route,sizeof(route)))return EINVAL;
		/* Navigation routes are unavailable until the seat has a remote consumer. */
		return ready&&!strcmp(route,"none")&&input->overlay&&input->overlay!=WINDOW_UAPI_ID_AUTO&&input->overlay!=input->id?0:EINVAL;
	}
	input->action=IME_KEY;
	if(count!=8||window_arg_u32(request,"code",&input->code)||window_arg_bool(request,"shift",&input->shift))return EINVAL;
	return window_ime_code_valid(input->code,input->shift)?0:EINVAL;
}

/* The compositor lock pins the scene; clients_lock keeps its delivery endpoints live. */
static window_client*window_input_target_locked(window_device*device,uint32_t id){
	for(window_client*client=device->clients;client;client=client->next)
		if(client->has_window&&!client->closing&&client->window_id==id)return client;
	return NULL;
}

static int window_inject_key_locked(
	window_seat*seat,window_client*manager,window_client*target,
	const window_info*info,const struct window_input_request*input,window_client**probed
){
	input_event_data key={.type=EV_KEY,.code=input->code,.value=input->pressed?1:0,.synthetic=true};
	window_seat_event source=window_seat_event_create(seat,WINDOW_SEAT_EVENT_KEYBOARD_KEY,NULL,&key);
	struct window_event event;
	bool armed,queued;
	window_seat_fill_target(&source,info,seat->pointer_x,seat->pointer_y,0);
	event=window_device_translate_input(&source);
	if(target->secure_input)return 0;
	queued=window_client_queue_input_event_armed(target,&event,false,&armed);
	/* The notice takes clients_lock itself, so it waits until the caller has let go. */
	if(armed&&window_client_get_locked(target))*probed=target;
	if(!queued)return EOVERFLOW;
	if(manager!=target){
		event.flags|=WINDOW_EVENT_GLOBAL;
		(void)window_client_queue_event_data_checked(manager,&event);
	}
	return 0;
}

static int window_input_action_locked(
	window_seat*seat,window_client*manager,const struct window_input_request*input,
	window_client**probed
){
	window_device*device=manager->device;
	window_compositor*compositor=seat->compositor;
	window_seat_ime*ime=&seat->ime;
	window_client*target,*overlay;
	window_info info;
	if(!window_manager_is_owner_locked(manager))return EPERM;
	if(input->action==IME_DISARM){
		if(ime->manager!=manager||ime->generation!=input->generation||ime->target->id!=input->id)return ESTALE;
		*ime=(window_seat_ime){0};
		return 0;
	}
	if(compositor->updating)return EAGAIN;
	target=window_input_target_locked(device,input->id);
	if(!target||!seat->keyboard_focus_valid||seat->keyboard_focus_id!=input->id||
		seat->focus_generation!=input->focus_serial||seat->desktop!=compositor->active_desktop||
		(compositor->modal&&compositor->modal!=target->win)||
		window_seat_visible_info_locked(seat,target->win,&info)!=0||
		info.config.keyboard_focus_ignore||info.config.input_ignore)return ESTALE;
	if(window_client_behind_lock_locked(target))return EBUSY;
	if(input->action==IME_ARM){
		if(input->generation<=manager->ime_generation)return ESTALE;
		overlay=window_input_target_locked(device,input->overlay);
		if(!overlay||window_seat_visible_info_locked(seat,overlay->win,&info)!=0||!info.config.keyboard_focus_ignore)return ESTALE;
		manager->ime_generation=input->generation;
		*ime=(window_seat_ime){
			.target=target->win,
			.overlay=overlay->win,
			.manager=manager,
			.target_client=target,
			.overlay_client=overlay,
			.field=input->field,
			.generation=input->generation,
		};
		return 0;
	}
	/* Do not get ahead of focus changes already queued for delivery. */
	if(seat->dispatching)return EAGAIN;
	if(input->action==INJECT_KEY)return window_inject_key_locked(seat,manager,target,&info,input,probed);
	if(ime->manager!=manager||ime->target!=target->win||ime->target_client!=target||
		ime->field!=input->field||ime->generation!=input->generation||
		!ime->overlay_client->has_window||ime->overlay_client->closing||
		window_seat_visible_info_locked(seat,ime->overlay,&info)!=0)return ESTALE;
	return window_client_queue_event_data_checked(target,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_IME_KEY,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=input->id,
		.ime_key={.field=input->field,.code=input->code,.shift=input->shift},
	})?0:ENOBUFS;
}

int window_manager_input_action(window_request*request,const char*action,uint32_t id){
	window_client*manager=request->client,*probed=NULL;
	window_device*device=manager->device;
	window_compositor*compositor=device->compositor;
	struct window_input_request input={.id=id};
	window_seat*seat;
	uintn_t flags;
	int r;
	if((r=window_ime_parse(request,action,&input)))return r;
	if(!compositor)return ENODEV;
	flags=spinlock_lock_irqsave(&compositor->lock);
	seat=compositor->seat;
	if(!window_seat_valid_locked(seat)||seat->stopping)r=ENODEV;
	else{
		spinlock_lock(&device->clients_lock);
		r=window_input_action_locked(seat,manager,&input,&probed);
		spinlock_unlock(&device->clients_lock);
	}
	spinlock_unlock_irqrestore(&compositor->lock,flags);
	if(probed){
		window_client_ui_notify(probed);
		window_client_put(probed);
	}
	return r;
}

void window_device_ime_revoke_client(window_client*client){
	window_compositor*compositor=client->device->compositor;
	window_seat*seat;
	uintn_t flags;
	if(!compositor)return;
	flags=spinlock_lock_irqsave(&compositor->lock);
	seat=compositor->seat;
	if(seat&&(seat->ime.manager==client||seat->ime.target_client==client||seat->ime.overlay_client==client))
		seat->ime=(window_seat_ime){0};
	spinlock_unlock_irqrestore(&compositor->lock,flags);
}

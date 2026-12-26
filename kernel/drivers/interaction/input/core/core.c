/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic input device and event core
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/time/timer.h>
#include<kernel/task/handoff.h>
#include<kernel/task/workqueue.h>
#include<kernel/interaction/input/input.h>
#include<kernel/video/kiosk-guard.h>
#include"stream/input-stream-private.h"

static input_dev*input_devices;
static input_handler*input_handlers;
static unsigned input_handler_count;
static spinlock input_lock=spinlock_initiator;
static void input_repeat(work_struct*work);
static int input_dispatch_event(
	input_dev*dev,input_handler*source,void*ff_owner,bool synthetic,
	unsigned type,unsigned code,int value
);
static DECLARE_DELAYED_WORK(input_repeat_work,input_repeat);

#define INPUT_HANDLER_MAX 64U

static bool input_grab_transition_locked(input_dev*dev,input_handler*owner);
static void input_grab_drain(input_dev*dev);

static bool handler_matches(input_handler*handler,input_dev*dev){
	return !handler->match||handler->match(dev,handler->data);
}

static bool input_handler_get_locked(input_handler*handler){
	if(!handler||!handler->registered)return false;
	if(!handler->callbacks)completion_reinit(&handler->callbacks_idle);
	handler->callbacks++;
	return true;
}

static bool input_device_get_locked(input_dev*dev){
	if(!dev||!dev->registered)return false;
	if(!dev->users)completion_reinit(&dev->users_idle);
	dev->users++;
	return true;
}

static void input_handler_put(input_handler*handler){
	bool idle=false;
	uintn_t flags;
	if(!handler)return;
	flags=spinlock_lock_irqsave(&input_lock);
	if(handler->callbacks)idle=--handler->callbacks==0;
	spinlock_unlock_irqrestore(&input_lock,flags);
	if(idle)complete_all(&handler->callbacks_idle);
}

static size_t input_handler_snapshot_locked(input_handler**snapshot){
	size_t count=0;
	if(!snapshot)return 0;
	for(input_handler*handler=input_handlers;handler;handler=handler->next){
		if(unlikely(count>=INPUT_HANDLER_MAX))break;
		if(input_handler_get_locked(handler))snapshot[count++]=handler;
	}
	return count;
}

static uint64_t input_repeat_after(uint64_t now,unsigned delay){
	return delay>UINT64_MAX-now?UINT64_MAX:now+delay;
}

static void input_repeat_cancel_locked(input_dev*dev){
	dev->repeat_active=false;
	dev->repeat_synthetic=false;
	dev->repeat_deadline_ms=0;
	dev->repeat_generation++;
}

// a key pressed or let go: what is due now is looked at again, at once
static void input_repeat_notify(void){
	(void)mod_delayed_work(system_wq,&input_repeat_work,0);
}

static bool input_repeat_event_locked(
	input_dev*dev,unsigned type,unsigned code,
	int value,uint64_t now,bool synthetic
){
	if(type!=EV_KEY||value==2)return false;
	if(
		value&&dev->softrepeat&&
		(dev->evbit[EV_REP/64U]&BIT(EV_REP%64U))&&
		dev->rep[REP_DELAY]&&dev->rep[REP_PERIOD]
	){
		dev->repeat_key=code;
		dev->repeat_synthetic=synthetic;
		dev->repeat_deadline_ms=input_repeat_after(now,dev->rep[REP_DELAY]);
		dev->repeat_generation++;
		dev->repeat_active=true;
		return true;
	}
	if(!dev->repeat_active)return false;
	input_repeat_cancel_locked(dev);
	return true;
}

static bool input_repeat_select_locked(
	uint64_t now,input_dev**selected,unsigned*key,
	uint64_t*generation,uint64_t*next_deadline,bool*synthetic
){
	input_dev*dev;
	*selected=NULL,*next_deadline=UINT64_MAX,*synthetic=false;
	for(dev=input_devices;dev;dev=dev->next){
		bool valid;
		uintn_t flags=spinlock_lock_irqsave(&dev->event_lock);
		if(!dev->repeat_active){
			spinlock_unlock_irqrestore(&dev->event_lock,flags);
			continue;
		}
		valid=dev->registered&&dev->softrepeat&&dev->rep[REP_PERIOD]&&
			dev->repeat_key<=KEY_MAX&&
			!!(dev->keystate[dev->repeat_key/64U]&BIT(dev->repeat_key%64U));
		if(!valid){
			input_repeat_cancel_locked(dev);
			spinlock_unlock_irqrestore(&dev->event_lock,flags);
			continue;
		}
		if(dev->repeat_deadline_ms<=now){
			if(input_device_get_locked(dev)){
				*selected=dev;
				*key=dev->repeat_key;
				*generation=dev->repeat_generation;
				*synthetic=dev->repeat_synthetic;
				dev->repeat_deadline_ms=input_repeat_after(now,dev->rep[REP_PERIOD]);
			}
		}else *next_deadline=MIN(*next_deadline,dev->repeat_deadline_ms);
		spinlock_unlock_irqrestore(&dev->event_lock,flags);
		if(*selected)return true;
	}
	return false;
}

static bool input_repeat_current(input_dev*dev,unsigned key,uint64_t generation){
	bool current;
	uintn_t flags=spinlock_lock_irqsave(&dev->event_lock);
	current=dev->registered&&dev->repeat_active&&dev->repeat_key==key&&
		dev->repeat_generation==generation&&dev->rep[REP_PERIOD]&&
		!!(dev->keystate[key/64U]&BIT(key%64U));
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	return current;
}

// each repeat that is due sent, then again when the next one is
static void input_repeat(work_struct*work){
	(void)work;
	for(;;){
		input_dev*dev;
		uint64_t now,next_deadline,generation;
		uintn_t flags;
		unsigned key;
		bool synthetic;
		flags=spinlock_lock_irqsave(&input_lock);
		now=timer_read_milliseconds();
		if(input_repeat_select_locked(
			now,&dev,&key,&generation,&next_deadline,&synthetic
		)){
			spinlock_unlock_irqrestore(&input_lock,flags);
			if(input_repeat_current(dev,key,generation)){
				(void)input_dispatch_event(dev,NULL,NULL,synthetic,
					EV_KEY,key,2);
				(void)input_dispatch_event(dev,NULL,NULL,synthetic,
					EV_SYN,SYN_REPORT,0);
			}
			input_device_put(dev);
			continue;
		}
		// none held: a key pressed brings it back
		if(next_deadline!=UINT64_MAX)
			(void)schedule_delayed_work(&input_repeat_work,next_deadline>now?next_deadline-now:1);
		spinlock_unlock_irqrestore(&input_lock,flags);
		return;
	}
}

static input_dev*input_device_next_locked(input_dev*dev){
	input_dev*next=dev?dev->next:input_devices;
	if(next&&input_device_get(next)!=0)return NULL;
	return next;
}

static uint64_t*capability_bitmap(input_dev*dev,unsigned type,unsigned code,unsigned*maximum){
	if(!dev||!maximum)return NULL;
	switch(type){
		case EV_SYN:*maximum=EV_MAX;return dev->evbit;
		case EV_KEY:*maximum=KEY_MAX;return dev->keybit;
		case EV_REL:*maximum=REL_MAX;return dev->relbit;
		case EV_ABS:*maximum=ABS_MAX;return dev->absbit;
		case EV_SW:*maximum=SW_MAX;return dev->swbit;
		case EV_MSC:*maximum=MSC_MAX;return dev->mscbit;
		case EV_LED:*maximum=LED_MAX;return dev->ledbit;
		case EV_SND:*maximum=SND_MAX;return dev->sndbit;
		case EV_REP:*maximum=REP_MAX;return dev->repbit;
		case EV_FF:*maximum=FF_MAX;return dev->ffbit;
		default:(void)code;return NULL;
	}
}

int input_set_capability(input_dev*dev,unsigned type,unsigned code){
	unsigned maximum;
	uint64_t*bitmap;
	if(unlikely(!dev||type>EV_MAX))RET(EINVAL);
	if(type==EV_PWR){
		dev->evbit[type/64U]|=BIT(type%64U);
		return 0;
	}
	bitmap=capability_bitmap(dev,type,code,&maximum);
	if(unlikely(!bitmap||code>maximum))RET(EINVAL);
	bitmap[code/64U]|=BIT(code%64U);
	dev->evbit[type/64U]|=BIT(type%64U);
	return 0;
}

bool input_test_capability(input_dev*dev,unsigned type,unsigned code){
	unsigned maximum;
	uint64_t*bitmap;
	if(!dev||type>EV_MAX)return false;
	if(type==EV_PWR)return !!(dev->evbit[type/64U]&BIT(type%64U));
	bitmap=capability_bitmap(dev,type,code,&maximum);
	return bitmap&&code<=maximum&&!!(bitmap[code/64U]&BIT(code%64U));
}

static bool input_ime_has_keys(input_dev*dev,const unsigned*keys,size_t count){
	if(!dev||!keys)return false;
	for(size_t index=0;index<count;index++)
		if(!input_test_capability(dev,EV_KEY,keys[index]))return false;
	return true;
}

static bool input_ime_has_any_key(input_dev*dev,const unsigned*keys,size_t count){
	if(!dev||!keys)return false;
	for(size_t index=0;index<count;index++)
		if(input_test_capability(dev,EV_KEY,keys[index]))return true;
	return false;
}

static uint32_t input_ime_derive_roles(input_dev*dev){
	static const unsigned typing_keys[]={KEY_A,KEY_SPACE,KEY_ENTER};
	static const unsigned remote_directions[]={KEY_LEFT,KEY_RIGHT,KEY_UP,KEY_DOWN};
	static const unsigned remote_select[]={KEY_ENTER,KEY_KPENTER,KEY_OK,KEY_SELECT};
	static const unsigned controller_keys[]={
		BTN_DPAD_LEFT,BTN_DPAD_RIGHT,BTN_DPAD_UP,BTN_DPAD_DOWN,BTN_SOUTH
	};
	uint32_t roles=0;
	bool direct,controller_dpad,controller_hat;
	if(!dev)return 0;
	direct=!!(dev->properties&INPUT_PROP_DIRECT)||dev->kind==INPUT_DEVICE_TOUCHSCREEN;
	if(dev->kind==INPUT_DEVICE_KEYBOARD&&input_ime_has_keys(
		dev,typing_keys,ARRAY_SIZE(typing_keys)))
		roles|=INPUT_IME_ROLE_BIT(INPUT_IME_ROLE_PHYSICAL);
	if(direct&&(
		input_test_capability(dev,EV_ABS,ABS_X)||
		input_test_capability(dev,EV_ABS,ABS_MT_POSITION_X)))
		roles|=INPUT_IME_ROLE_BIT(INPUT_IME_ROLE_TOUCH);
	if(!direct&&(
		dev->kind==INPUT_DEVICE_MOUSE||dev->kind==INPUT_DEVICE_TOUCHPAD||
		dev->kind==INPUT_DEVICE_TABLET||(dev->properties&INPUT_PROP_POINTER)||
		input_test_capability(dev,EV_REL,REL_X)||
		input_test_capability(dev,EV_REL,REL_Y)||
		input_test_capability(dev,EV_ABS,ABS_X)||
		input_test_capability(dev,EV_ABS,ABS_Y)))
		roles|=INPUT_IME_ROLE_BIT(INPUT_IME_ROLE_POINTER);
	if(dev->kind==INPUT_DEVICE_REMOTE_CONTROL&&
		input_ime_has_keys(dev,remote_directions,ARRAY_SIZE(remote_directions))&&
		input_ime_has_any_key(dev,remote_select,ARRAY_SIZE(remote_select)))
		roles|=INPUT_IME_ROLE_BIT(INPUT_IME_ROLE_REMOTE);
	controller_dpad=input_ime_has_keys(dev,controller_keys,ARRAY_SIZE(controller_keys));
	controller_hat=input_test_capability(dev,EV_ABS,ABS_HAT0X)&&
		input_test_capability(dev,EV_ABS,ABS_HAT0Y)&&
		input_test_capability(dev,EV_KEY,BTN_SOUTH);
	if(controller_dpad||controller_hat)
		roles|=INPUT_IME_ROLE_BIT(INPUT_IME_ROLE_CONTROLLER);
	return roles&INPUT_IME_ROLE_MASK;
}

uint32_t input_get_ime_roles(input_dev*dev){
	return dev&&!dev->detached?dev->ime_roles:0;
}

const char*input_ime_role_name(input_ime_role role){
	switch(role){
		case INPUT_IME_ROLE_PHYSICAL:return "physical";
		case INPUT_IME_ROLE_TOUCH:return "touch";
		case INPUT_IME_ROLE_POINTER:return "pointer";
		case INPUT_IME_ROLE_REMOTE:return "remote";
		case INPUT_IME_ROLE_CONTROLLER:return "controller";
		default:return NULL;
	}
}

int input_ime_role_from_name(const char*name,input_ime_role*role){
	if(!name||!role)return EINVAL;
	for(input_ime_role candidate=0;candidate<INPUT_IME_ROLE_COUNT;candidate++)
		if(!strcmp(name,input_ime_role_name(candidate))){
			*role=candidate;
			return 0;
		}
	return ENOENT;
}

int input_set_abs_params(input_dev*dev,unsigned code,int minimum,int maximum,int fuzz,int flat,int resolution){
	input_absinfo*info;
	int r;
	if(unlikely(!dev||code>ABS_MAX||minimum>maximum||fuzz<0||flat<0||resolution<0))RET(EINVAL);
	if(unlikely((r=input_set_capability(dev,EV_ABS,code))!=0))return r;
	info=&dev->absinfo[code];
	info->minimum=minimum,info->maximum=maximum,info->fuzz=fuzz;
	info->flat=flat,info->resolution=resolution;
	return 0;
}

int input_register_device(input_dev*dev){
	input_dev*it;
	input_endpoint*endpoint;
	input_handler*handlers[INPUT_HANDLER_MAX];
	size_t handler_count;
	input_event_data*events;
	uintn_t flags,event_flags;
	int r;
	if(unlikely(!dev||!dev->name||!dev->name[0]))RET(EINVAL);
	if(unlikely(!(events=zalloc(sizeof(*events)*INPUT_EVENT_QUEUE_LEN))))RET(ENOMEM);
	flags=spinlock_lock_irqsave(&input_lock);
	for(it=input_devices;it;it=it->next)if(it==dev)break;
	if(it||dev->registered){
		spinlock_unlock_irqrestore(&input_lock,flags);
		free(events);
		RET(EEXIST);
	}
	spinlock_unlock_irqrestore(&input_lock,flags);
	/* A device on a panel names it, so the output showing that panel can take its input. */
	if(dev->panel_resolved)dev->panel_fdt=NULL,dev->panel_resolved=false;
	if(!dev->panel_fdt&&dev->dev&&dev->dev->of.fdt){
		of_phandle_args panel;
		if(!of_parse_phandle_with_fixed_args(&dev->dev->of,"panel",0,0,&panel)){
			/* The tree itself, not the of_node's handle to it, so it compares and reads as a blob. */
			dev->panel_fdt=of_node_get_fdt(&panel.node),dev->panel_node=panel.node.node;
			dev->panel_resolved=true;
		}
	}
	spinlock_init(&dev->event_lock);
	completion_init(&dev->users_idle,"input-users");
	dev->users=0;
	dev->grab=NULL;
	dev->grab_seq=0;
	dev->grab_edge_head=dev->grab_edge_count=0;
	dev->grab_edges_lost=0,dev->grab_notifying=false;
	dev->events=events;
	dev->event_head=dev->event_count=0;
	dev->event_sequence=dev->dropped_events=0;
	dev->repeat_deadline_ms=dev->repeat_generation=0;
	dev->repeat_key=0,dev->repeat_synthetic=false,dev->repeat_active=false;
	if(!dev->rep[REP_DELAY]&&!dev->rep[REP_PERIOD]){
		input_enable_softrepeat(dev,250U,33U);
	}
	memzero(dev->keystate,sizeof(dev->keystate));
	memzero(dev->swstate,sizeof(dev->swstate));
	memzero(dev->ledstate,sizeof(dev->ledstate));
	memzero(dev->sndstate,sizeof(dev->sndstate));
	dev->evbit[EV_SYN/64U]|=BIT(EV_SYN%64U);
	if(dev->kind==INPUT_DEVICE_KEYBOARD){
		(void)input_set_capability(dev,EV_REP,REP_DELAY);
		(void)input_set_capability(dev,EV_REP,REP_PERIOD);
	}
	dev->ime_roles=input_ime_derive_roles(dev);
	if((r=input_keymap_prepare(dev))!=0){
		free(events);
		input_keymap_release(dev);
		return r;
	}
	if(!(endpoint=input_stream_prepare())){
		free(events);
		dev->events=NULL;
		input_keymap_release(dev);
		return ENOMEM;
	}
	flags=spinlock_lock_irqsave(&input_lock);
	event_flags=spinlock_lock_irqsave(&dev->event_lock);
	dev->registered=true;
	input_stream_bind_locked(dev,endpoint);
	spinlock_unlock_irqrestore(&dev->event_lock,event_flags);
	dev->next=input_devices,input_devices=dev;
	handler_count=input_handler_snapshot_locked(handlers);
	spinlock_unlock_irqrestore(&input_lock,flags);
	for(size_t i=0;i<handler_count;i++){
		input_handler*handler=handlers[i];
		if(handler_matches(handler,dev)&&handler->connect){
			r=handler->connect(dev,handler->data);
			if(r){
				for(size_t j=i;j<handler_count;j++)input_handler_put(handlers[j]);
				input_endpoint_put(endpoint);
				input_unregister_device(dev);
				return r;
			}
		}
		input_handler_put(handler);
	}
	r=input_stream_register(endpoint);
	input_endpoint_put(endpoint);
	if(r)input_unregister_device(dev);
	return r;
}

int input_unregister_device(input_dev*dev){
	input_dev**at;
	input_endpoint*endpoint;
	input_handler*handlers[INPUT_HANDLER_MAX];
	size_t handler_count;
	input_event_data*events;
	bool wake_repeat;
	uintn_t flags,event_flags;
	if(unlikely(!dev))RET(EINVAL);
	flags=spinlock_lock_irqsave(&input_lock);
	for(at=&input_devices;*at&&*at!=dev;at=&(*at)->next);
	if(!*at){
		spinlock_unlock_irqrestore(&input_lock,flags);
		RET(ENOENT);
	}
	*at=dev->next,dev->next=NULL;
	handler_count=input_handler_snapshot_locked(handlers);
	event_flags=spinlock_lock_irqsave(&dev->event_lock);
	bool drain=dev->grab&&input_grab_transition_locked(dev,NULL);
	dev->registered=false;
	endpoint=dev->endpoint;
	input_stream_disconnect_locked(dev);
	wake_repeat=dev->repeat_active;
	input_repeat_cancel_locked(dev);
	events=dev->events;
	spinlock_unlock_irqrestore(&dev->event_lock,event_flags);
	spinlock_unlock_irqrestore(&input_lock,flags);
	/* Handlers learn that the grab ended before they are disconnected. */
	if(drain)input_grab_drain(dev);
	input_stream_unregister(endpoint);
	if(wake_repeat)input_repeat_notify();
	for(;;){
		int r;
		event_flags=spinlock_lock_irqsave(&dev->event_lock);
		if(!dev->users){
			spinlock_unlock_irqrestore(&dev->event_lock,event_flags);
			break;
		}
		spinlock_unlock_irqrestore(&dev->event_lock,event_flags);
		do{
			r=wait_for_completion(&dev->users_idle);
		}while(r==EINTR);
	}
	for(size_t i=0;i<handler_count;i++){
		input_handler*handler=handlers[i];
		if(handler_matches(handler,dev)&&handler->disconnect)
			handler->disconnect(dev,handler->data);
		input_handler_put(handler);
	}
	event_flags=spinlock_lock_irqsave(&dev->event_lock);
	dev->events=NULL;
	dev->event_head=dev->event_count=0;
	spinlock_unlock_irqrestore(&dev->event_lock,event_flags);
	free(events);
	input_ff_destroy(dev);
	input_keymap_release(dev);
	/* Disconnected handlers are done with it; the node may name another panel next time. */
	if(dev->panel_resolved)dev->panel_fdt=NULL,dev->panel_resolved=false;
	return 0;
}

/*
 * Every change of dev->grab goes through here, with input_lock and event_lock
 * held: it records the edge and returns true when the caller must drain the
 * edges once it has released both locks (it claimed grab_notifying).
 */
static bool input_grab_transition_locked(input_dev*dev,input_handler*owner){
	dev->grab=owner;
	input_stream_grab_locked(dev,owner!=NULL);
	dev->grab_seq++;
	if(dev->grab_edge_count==INPUT_GRAB_EDGES){
		dev->grab_edge_head=(dev->grab_edge_head+1U)%INPUT_GRAB_EDGES;
		dev->grab_edge_count--;
		if(dev->grab_edges_lost<UINT32_MAX)dev->grab_edges_lost++;
	}
	unsigned at=(dev->grab_edge_head+dev->grab_edge_count)%INPUT_GRAB_EDGES;
	dev->grab_edges[at]=(input_grab_edge){.seq=dev->grab_seq,.grabbed=owner!=NULL};
	dev->grab_edge_count++;
	if(dev->grab_notifying)return false;
	dev->grab_notifying=true;
	return true;
}

/*
 * The drainer delivers the waiting edges one at a time, in seq order, with no
 * core lock held. Its final empty check and the clearing of grab_notifying
 * share one event_lock section, so an edge recorded meanwhile is either seen
 * here or recorded by a caller that then drains it itself.
 */
static void input_grab_drain(input_dev*dev){
	input_handler*handlers[INPUT_HANDLER_MAX];
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&input_lock);
		uintn_t event_flags=spinlock_lock_irqsave(&dev->event_lock);
		if(!dev->grab_edge_count){
			dev->grab_notifying=false;
			spinlock_unlock_irqrestore(&dev->event_lock,event_flags);
			spinlock_unlock_irqrestore(&input_lock,flags);
			return;
		}
		input_grab_edge edge=dev->grab_edges[dev->grab_edge_head];
		uint32_t lost=dev->grab_edges_lost;
		dev->grab_edge_head=(dev->grab_edge_head+1U)%INPUT_GRAB_EDGES;
		dev->grab_edge_count--,dev->grab_edges_lost=0;
		spinlock_unlock_irqrestore(&dev->event_lock,event_flags);
		size_t count=input_handler_snapshot_locked(handlers);
		spinlock_unlock_irqrestore(&input_lock,flags);
		for(size_t i=0;i<count;i++){
			input_handler*handler=handlers[i];
			if(handler->grab_changed&&handler_matches(handler,dev))
				handler->grab_changed(dev,edge.seq,edge.grabbed,lost,handler->data);
			input_handler_put(handler);
		}
	}
}

int input_device_get(input_dev*dev){
	uintn_t flags;
	if(unlikely(!dev))return EINVAL;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	if(!input_device_get_locked(dev)){
		spinlock_unlock_irqrestore(&dev->event_lock,flags);
		return ENODEV;
	}
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	return 0;
}

void input_device_put(input_dev*dev){
	bool idle=false;
	uintn_t flags;
	if(!dev)return;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	if(dev->users)idle=--dev->users==0;
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	if(idle)complete_all(&dev->users_idle);
}

input_dev*input_find_device(const char*name){
	input_dev*dev;
	uintn_t flags;
	if(unlikely(!name))return NULL;
	flags=spinlock_lock_irqsave(&input_lock);
	for(dev=input_devices;dev&&strcmp(dev->name,name);dev=dev->next);
	spinlock_unlock_irqrestore(&input_lock,flags);
	return dev;
}

void input_set_attached(input_dev*dev,bool attached){
	input_handler*handlers[INPUT_HANDLER_MAX];
	size_t handler_count=0;
	uintn_t flags;
	if(unlikely(!dev))return;
	flags=spinlock_lock_irqsave(&input_lock);
	if(dev->detached!=!attached){
		dev->detached=!attached;
		if(dev->registered)handler_count=input_handler_snapshot_locked(handlers);
	}
	spinlock_unlock_irqrestore(&input_lock,flags);
	input_stream_set_attached(dev,attached);
	for(size_t i=0;i<handler_count;i++){
		input_handler*handler=handlers[i];
		if(handler_matches(handler,dev)&&handler->attach)handler->attach(dev,handler->data);
		input_handler_put(handler);
	}
}

/* A keyboard someone types text on, as opposed to buttons or a keypad, and plugged in. */
bool input_is_typing_keyboard(input_dev*dev){
	return dev&&dev->kind==INPUT_DEVICE_KEYBOARD&&!dev->detached&&
		input_test_capability(dev,EV_KEY,KEY_A)&&input_test_capability(dev,EV_KEY,KEY_SPACE)&&
		input_test_capability(dev,EV_KEY,KEY_ENTER);
}

unsigned input_count_typing_keyboards(void){
	unsigned count=0;
	uintn_t flags=spinlock_lock_irqsave(&input_lock);
	for(input_dev*dev=input_devices;dev;dev=dev->next)
		if(input_is_typing_keyboard(dev))count++;
	spinlock_unlock_irqrestore(&input_lock,flags);
	return count;
}

unsigned input_count_keyboard_docks(void){
	unsigned count=0;
	uintn_t flags=spinlock_lock_irqsave(&input_lock);
	for(input_dev*dev=input_devices;dev;dev=dev->next)
		if(dev->keyboard_dock&&input_is_typing_keyboard(dev))count++;
	spinlock_unlock_irqrestore(&input_lock,flags);
	return count;
}

unsigned input_count_pointers(void){
	unsigned count=0;
	uintn_t flags=spinlock_lock_irqsave(&input_lock);
	for(input_dev*dev=input_devices;dev;dev=dev->next)
		if(!dev->detached&&(dev->kind==INPUT_DEVICE_MOUSE||dev->kind==INPUT_DEVICE_TOUCHPAD))count++;
	spinlock_unlock_irqrestore(&input_lock,flags);
	return count;
}

int input_register_handler(input_handler*handler){
	input_dev*dev;
	uintn_t flags;
	if(unlikely(!handler||(!handler->event&&!handler->event_data&&!handler->event_seq)))RET(EINVAL);
	flags=spinlock_lock_irqsave(&input_lock);
	for(input_handler*it=input_handlers;it;it=it->next)if(it==handler){
		spinlock_unlock_irqrestore(&input_lock,flags);
		RET(EEXIST);
	}
	if(handler->registered||handler->unregistering||input_handler_count>=INPUT_HANDLER_MAX){
		spinlock_unlock_irqrestore(&input_lock,flags);
		RET(handler->unregistering?EBUSY:handler->registered?EEXIST:ENOSPC);
	}
	completion_init(&handler->callbacks_idle,"input-handler");
	handler->callbacks=0,handler->unregistering=false;
	handler->next=input_handlers,input_handlers=handler;
	handler->registered=true,input_handler_count++;
	input_handler_get_locked(handler);
	dev=input_device_next_locked(NULL);
	spinlock_unlock_irqrestore(&input_lock,flags);
	for(;dev;){
		input_dev*next;
		flags=spinlock_lock_irqsave(&input_lock);
		next=input_device_next_locked(dev);
		spinlock_unlock_irqrestore(&input_lock,flags);
		if(handler_matches(handler,dev)&&handler->connect){
			int r=handler->connect(dev,handler->data);
			input_device_put(dev);
			if(r){
				if(next)input_device_put(next);
				input_handler_put(handler);
				input_unregister_handler(handler);
				return r;
			}
		}else input_device_put(dev);
		dev=next;
	}
	input_handler_put(handler);
	return 0;
}

int input_unregister_handler(input_handler*handler){
	input_handler**at;
	input_dev*dev;
	uintn_t flags;
	if(unlikely(!handler))RET(EINVAL);
	flags=spinlock_lock_irqsave(&input_lock);
	for(at=&input_handlers;*at&&*at!=handler;at=&(*at)->next);
	if(!*at){
		spinlock_unlock_irqrestore(&input_lock,flags);
		RET(ENOENT);
	}
	*at=handler->next,handler->registered=false,handler->unregistering=true;
	input_handler_count--;
	/* The implicit release of the handler's grabs is an ordinary transition. */
	for(;;){
		input_dev*grabbed=NULL;
		bool drain=false;
		for(input_dev*current=input_devices;current&&!grabbed;current=current->next){
			uintn_t event_flags=spinlock_lock_irqsave(&current->event_lock);
			if(current->grab==handler&&input_device_get_locked(current)){
				drain=input_grab_transition_locked(current,NULL);
				grabbed=current;
			}
			spinlock_unlock_irqrestore(&current->event_lock,event_flags);
		}
		spinlock_unlock_irqrestore(&input_lock,flags);
		if(!grabbed)break;
		if(drain)input_grab_drain(grabbed);
		input_device_put(grabbed);
		flags=spinlock_lock_irqsave(&input_lock);
	}
	for(;;){
		unsigned callbacks;
		flags=spinlock_lock_irqsave(&input_lock);
		callbacks=handler->callbacks;
		spinlock_unlock_irqrestore(&input_lock,flags);
		if(!callbacks)break;
		do{
			int r=wait_for_completion(&handler->callbacks_idle);
			if(r!=EINTR)break;
		}while(true);
	}
	flags=spinlock_lock_irqsave(&input_lock);
	dev=input_device_next_locked(NULL);
	spinlock_unlock_irqrestore(&input_lock,flags);
	for(;dev;){
		input_dev*next;
		flags=spinlock_lock_irqsave(&input_lock);
		next=input_device_next_locked(dev);
		spinlock_unlock_irqrestore(&input_lock,flags);
		if(handler_matches(handler,dev)&&handler->disconnect)
			handler->disconnect(dev,handler->data);
		input_device_put(dev);
		dev=next;
	}
	flags=spinlock_lock_irqsave(&input_lock);
	handler->unregistering=false;
	spinlock_unlock_irqrestore(&input_lock,flags);
	return 0;
}

int input_grab_device(input_dev*dev,input_handler*handler){
	uintn_t flags;
	if(unlikely(!dev||!handler))return EINVAL;
	flags=spinlock_lock_irqsave(&input_lock);
	if(!dev->registered||!handler->registered){
		spinlock_unlock_irqrestore(&input_lock,flags);
		return ENODEV;
	}
	if(dev->grab){
		spinlock_unlock_irqrestore(&input_lock,flags);
		return EBUSY;
	}
	uintn_t event_flags=spinlock_lock_irqsave(&dev->event_lock);
	bool drain=input_grab_transition_locked(dev,handler);
	spinlock_unlock_irqrestore(&dev->event_lock,event_flags);
	spinlock_unlock_irqrestore(&input_lock,flags);
	if(drain)input_grab_drain(dev);
	return 0;
}

int input_release_device(input_dev*dev,input_handler*handler){
	uintn_t flags;
	if(unlikely(!dev||!handler))return EINVAL;
	flags=spinlock_lock_irqsave(&input_lock);
	if(dev->grab!=handler){
		spinlock_unlock_irqrestore(&input_lock,flags);
		return EINVAL;
	}
	uintn_t event_flags=spinlock_lock_irqsave(&dev->event_lock);
	bool drain=input_grab_transition_locked(dev,NULL);
	spinlock_unlock_irqrestore(&dev->event_lock,event_flags);
	spinlock_unlock_irqrestore(&input_lock,flags);
	if(drain)input_grab_drain(dev);
	return 0;
}

static bool input_event_supported(input_dev*dev,unsigned type,unsigned code,int value){
	if(!dev||type>EV_MAX||code>UINT16_MAX||!(dev->evbit[type/64U]&BIT(type%64U)))return false;
	if(type==EV_FF)return value>=0;
	if(type==EV_PWR||type==EV_SYN)return true;
	if(type==EV_REP&&value<0)return false;
	return input_test_capability(dev,type,code);
}

static bool input_store_event(input_dev*dev,input_event_data*event,bool*wake_repeat){
	unsigned index;
	unsigned type=event->type,code=event->code;
	int value=event->value;
	uintn_t flags;
	if(wake_repeat)*wake_repeat=false;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	if(unlikely(!dev->registered||!dev->events)){
		spinlock_unlock_irqrestore(&dev->event_lock,flags);
		return false;
	}
	event->sequence=dev->event_sequence++;
	if(type==EV_KEY&&(value==0||value==1)){
		if(value)dev->keystate[code/64U]|=BIT(code%64U);
		else dev->keystate[code/64U]&=~BIT(code%64U);
	}else if(type==EV_SW){
		if(value)dev->swstate[code/64U]|=BIT(code%64U);
		else dev->swstate[code/64U]&=~BIT(code%64U);
	}else if(type==EV_LED){
		if(value)dev->ledstate[code/64U]|=BIT(code%64U);
		else dev->ledstate[code/64U]&=~BIT(code%64U);
	}else if(type==EV_SND){
		if(value)dev->sndstate[code/64U]|=BIT(code%64U);
		else dev->sndstate[code/64U]&=~BIT(code%64U);
	}else if(type==EV_REP){
		dev->rep[code]=(unsigned)value;
	}else if(type==EV_ABS){
		if(code==ABS_MT_SLOT&&value>=0&&(unsigned)value<dev->mt_slot_count)dev->mt_slot=(unsigned)value;
		dev->absinfo[code].value=value;
		if(code>=INPUT_MT_VALUE_MIN&&code<=INPUT_MT_VALUE_MAX&&dev->mt_slot<dev->mt_slot_count)
			dev->mt_values[dev->mt_slot][code-INPUT_MT_VALUE_MIN]=value;
		if(code==ABS_MT_TRACKING_ID&&dev->mt_slot<dev->mt_slot_count)
			dev->mt_tracking_id[dev->mt_slot]=value;
	}
	if(dev->event_count==INPUT_EVENT_QUEUE_LEN){
		dev->event_head=(dev->event_head+1U)%INPUT_EVENT_QUEUE_LEN;
		dev->event_count--,dev->dropped_events++;
	}
	index=(dev->event_head+dev->event_count)%INPUT_EVENT_QUEUE_LEN;
	dev->events[index]=*event,dev->event_count++;
	if(wake_repeat)*wake_repeat=input_repeat_event_locked(
		dev,type,code,value,event->timestamp_ms,event->synthetic
	);
	input_stream_publish_locked(dev,event);
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	return true;
}

static bool input_event_targets_device(unsigned type){
	return type==EV_MSC||type==EV_LED||type==EV_SND||type==EV_REP||type==EV_FF||type==EV_PWR;
}

static int input_dispatch_event(input_dev*dev,input_handler*source,void*ff_owner,
	bool synthetic,unsigned type,unsigned code,int value){
	input_event_data event;
	input_handler*handlers[INPUT_HANDLER_MAX];
	input_handler*grab=NULL;
	uint64_t grab_seq=0;
	size_t handler_count=0;
	bool wake_repeat=false;
	uintn_t flags;
	int r,result=0;
	if((r=kiosk_guard_input_check(synthetic||source!=NULL))!=0)return r;
	if(unlikely(!dev))return ENODEV;
	if(unlikely((r=input_device_get(dev))!=0))return r;
	if(!input_event_supported(dev,type,code,value))goto done;
	flags=spinlock_lock_irqsave(&input_lock);
	if(!dev->registered||(source&&(!source->registered||(dev->grab&&dev->grab!=source)))){
		/* A source is told its event went nowhere; only a driver's is dropped quietly. */
		if(source)result=!dev->registered?ENODEV:!source->registered?ESTALE:EBUSY;
		spinlock_unlock_irqrestore(&input_lock,flags);
		goto done;
	}
	grab=dev->grab;
	grab_seq=dev->grab_seq;
	handler_count=input_handler_snapshot_locked(handlers);
	spinlock_unlock_irqrestore(&input_lock,flags);
	event=(input_event_data){
		.timestamp_ms=timer_read_milliseconds(),
		.type=(uint16_t)type,
		.code=(uint16_t)code,
		.value=value,
		.synthetic=synthetic||source!=NULL,
	};
	if(type==EV_ABS&&code<=ABS_MAX){
		uintn_t abs_flags=spinlock_lock_irqsave(&dev->event_lock);
		event.minimum=dev->absinfo[code].minimum;
		event.maximum=dev->absinfo[code].maximum;
		spinlock_unlock_irqrestore(&dev->event_lock,abs_flags);
	}
	for(size_t i=0;i<handler_count;i++){
		input_handler*handler=handlers[i];
		if(handler->consume&&handler_matches(handler,dev)&&
			handler->consume(dev,type,code,value,handler->data)){
			for(size_t j=0;j<handler_count;j++)input_handler_put(handlers[j]);
			input_device_put(dev);
			return 0;
		}
	}
	if(!input_store_event(dev,&event,&wake_repeat)){
		if(source)result=ENODEV;
		goto put_handlers;
	}
	if(wake_repeat)input_repeat_notify();
	if(source&&input_event_targets_device(type)){
		if(type==EV_FF)result=input_ff_event_owned(dev,type,code,value,ff_owner);
		else if(dev->output_event)(void)dev->output_event(dev,type,code,value);
	}
	for(size_t i=0;i<handler_count;i++){
		input_handler*handler=handlers[i];
		if(handler_matches(handler,dev)&&(!grab||handler==grab)){
			if(handler->event_seq)handler->event_seq(dev,&event,grab_seq,handler->data);
			else if(handler->event_data)handler->event_data(dev,&event,handler->data);
			else handler->event(dev,type,code,value,handler->data);
		}
		input_handler_put(handler);
	}
	input_device_put(dev);
	return result;
put_handlers:
	for(size_t i=0;i<handler_count;i++)input_handler_put(handlers[i]);
done:
	input_device_put(dev);
	return result;
}

void input_event(input_dev*dev,unsigned type,unsigned code,int value){
	(void)input_dispatch_event(dev,NULL,NULL,false,type,code,value);
}

void input_inject_event(input_dev*dev,input_handler*source,unsigned type,unsigned code,int value){
	(void)input_inject_event_owned(dev,source,NULL,type,code,value);
}

int input_inject_event_owned(input_dev*dev,input_handler*source,void*ff_owner,unsigned type,unsigned code,int value){
	if(unlikely(!source))return EINVAL;
	return input_dispatch_event(dev,source,ff_owner,true,type,code,value);
}

void input_report_key(input_dev*dev,unsigned code,bool pressed){
	input_event(dev,EV_KEY,code,pressed?1:0);
}

void input_report_rel(input_dev*dev,unsigned code,int value){
	if(value)input_event(dev,EV_REL,code,value);
}

void input_report_abs(input_dev*dev,unsigned code,int value){
	input_absinfo*info;
	uintn_t flags;
	if(unlikely(!dev||code>ABS_MAX))return;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	info=&dev->absinfo[code];
	if(info->minimum<info->maximum)
		value=MAX(info->minimum,MIN(info->maximum,value));
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	input_event(dev,EV_ABS,code,value);
}

void input_report_switch(input_dev*dev,unsigned code,bool enabled){
	input_event(dev,EV_SW,code,enabled?1:0);
}

void input_report_msc(input_dev*dev,unsigned code,int value){
	input_event(dev,EV_MSC,code,value);
}

void input_sync(input_dev*dev){
	input_event(dev,EV_SYN,SYN_REPORT,0);
}

void input_enable_softrepeat(input_dev*dev,unsigned delay,unsigned period){
	if(!dev)return;
	dev->softrepeat=true;
	dev->rep[REP_DELAY]=delay;
	dev->rep[REP_PERIOD]=period;
}

int input_set_repeat(input_dev*dev,unsigned delay,unsigned period){
	if(!dev||!input_test_capability(dev,EV_REP,REP_DELAY)||
		!input_test_capability(dev,EV_REP,REP_PERIOD))return ENOSYS;
	input_event(dev,EV_REP,REP_DELAY,(int)delay);
	input_event(dev,EV_REP,REP_PERIOD,(int)period);
	return 0;
}

int input_mt_init_slots(input_dev*dev,unsigned slots,unsigned flags){
	if(unlikely(!dev||!slots||slots>INPUT_MT_MAX_SLOTS||(flags&~(INPUT_MT_POINTER|INPUT_MT_DIRECT|INPUT_MT_DROP_UNUSED))))return EINVAL;
	dev->mt_slot_count=slots,dev->mt_slot=0,dev->mt_next_tracking_id=0;
	dev->mt_flags=flags,dev->mt_active=0,dev->mt_seen=0;
	for(unsigned i=0;i<slots;i++){
		memzero(dev->mt_values[i],sizeof(dev->mt_values[i]));
		dev->mt_tracking_id[i]=-1;
		dev->mt_values[i][ABS_MT_TRACKING_ID-INPUT_MT_VALUE_MIN]=-1;
	}
	CHKRET(input_set_abs_params(dev,ABS_MT_SLOT,0,(int)slots-1,0,0,0));
	CHKRET(input_set_abs_params(dev,ABS_MT_TRACKING_ID,-1,65535,0,0,0));
	CHKRET(input_set_abs_params(dev,ABS_MT_TOOL_TYPE,MT_TOOL_FINGER,MT_TOOL_MAX,0,0,0));
	if(flags&INPUT_MT_DIRECT)dev->properties|=INPUT_PROP_DIRECT;
	if(flags&INPUT_MT_POINTER)dev->properties|=INPUT_PROP_POINTER;
	return 0;
}

void input_mt_slot(input_dev*dev,unsigned slot){
	if(!dev||slot>=dev->mt_slot_count)return;
	dev->mt_slot=slot;
	input_report_abs(dev,ABS_MT_SLOT,(int)slot);
}

void input_mt_report_slot_state(input_dev*dev,unsigned tool,bool active){
	unsigned slot,id;
	uint32_t bit;
	if(!dev||(slot=dev->mt_slot)>=dev->mt_slot_count||tool>MT_TOOL_MAX)return;
	bit=BIT(slot),dev->mt_seen|=bit;
	if(active){
		input_report_abs(dev,ABS_MT_TOOL_TYPE,(int)tool);
		if(!(dev->mt_active&bit)){
			id=dev->mt_next_tracking_id++&0xffffU;
			dev->mt_tracking_id[slot]=(int)id;
			dev->mt_active|=bit;
			input_report_abs(dev,ABS_MT_TRACKING_ID,(int)id);
		}
	}else if(dev->mt_active&bit){
		dev->mt_active&=~bit,dev->mt_tracking_id[slot]=-1;
		input_report_abs(dev,ABS_MT_TRACKING_ID,-1);
	}
}

void input_mt_report_slot_inactive(input_dev*dev){
	input_mt_report_slot_state(dev,MT_TOOL_FINGER,false);
}

void input_mt_sync_frame(input_dev*dev){
	uint32_t stale;
	if(!dev||!dev->mt_slot_count)return;
	stale=(dev->mt_flags&INPUT_MT_DROP_UNUSED)?
		(dev->mt_active&~dev->mt_seen):0;
	for(unsigned slot=0;slot<dev->mt_slot_count;slot++)if(stale&BIT(slot)){
		input_mt_slot(dev,slot);
		input_mt_report_slot_inactive(dev);
	}
	dev->mt_seen=0;
}

int input_mt_get_slots(
	input_dev*dev,unsigned code,int*values,unsigned count,
	unsigned*copied
){
	unsigned slots;
	uintn_t flags;
	if(copied)*copied=0;
	if(!dev||(!values&&count)||!copied||code<INPUT_MT_VALUE_MIN||code>INPUT_MT_VALUE_MAX)return EINVAL;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	if(!dev->registered||!dev->mt_slot_count){
		spinlock_unlock_irqrestore(&dev->event_lock,flags);
		return EINVAL;
	}
	slots=MIN(count,dev->mt_slot_count);
	for(unsigned slot=0;slot<slots;slot++)values[slot]=dev->mt_values[slot][code-INPUT_MT_VALUE_MIN];
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	*copied=slots;
	return 0;
}

static bool input_property_present(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

int touchscreen_parse_properties(input_dev*dev,bool multitouch,touchscreen_properties*properties){
	uint32_t size_x,size_y;
	unsigned x=multitouch?ABS_MT_POSITION_X:ABS_X;
	unsigned y=multitouch?ABS_MT_POSITION_Y:ABS_Y;
	int r;
	if(unlikely(!dev||!dev->dev||!properties))return EINVAL;
	memzero(properties,sizeof(*properties));
	r=of_read_u32(&dev->dev->of,"touchscreen-size-x",&size_x);
	if(r==-FDT_ERR_NOTFOUND&&input_test_capability(dev,EV_ABS,x)&&dev->absinfo[x].maximum>=0)
		size_x=(uint32_t)dev->absinfo[x].maximum+1U;
	else if(r)return r==-FDT_ERR_NOTFOUND?ENOENT:r;
	r=of_read_u32(&dev->dev->of,"touchscreen-size-y",&size_y);
	if(r==-FDT_ERR_NOTFOUND&&input_test_capability(dev,EV_ABS,y)&&dev->absinfo[y].maximum>=0)
		size_y=(uint32_t)dev->absinfo[y].maximum+1U;
	else if(r)return r==-FDT_ERR_NOTFOUND?ENOENT:r;
	if(unlikely(!size_x||!size_y||size_x>INT_MAX||size_y>INT_MAX))
		return ERANGE;
	properties->max_x=size_x-1U,properties->max_y=size_y-1U;
	properties->invert_x=input_property_present(dev->dev,"touchscreen-inverted-x");
	properties->invert_y=input_property_present(dev->dev,"touchscreen-inverted-y");
	properties->swap_x_y=input_property_present(dev->dev,"touchscreen-swapped-x-y");
	CHKRET(input_set_abs_params(dev,x,0,(int)(properties->swap_x_y?properties->max_y:properties->max_x),0,0,0));
	CHKRET(input_set_abs_params(dev,y,0,(int)(properties->swap_x_y?properties->max_x:properties->max_y),0,0,0));
	return 0;
}

void touchscreen_report_pos(input_dev*dev,const touchscreen_properties*properties,uint32_t x,uint32_t y,bool multitouch){
	uint32_t value;
	if(!dev||!properties)return;
	x=MIN(x,properties->max_x),y=MIN(y,properties->max_y);
	if(properties->invert_x)x=properties->max_x-x;
	if(properties->invert_y)y=properties->max_y-y;
	if(properties->swap_x_y)value=x,x=y,y=value;
	input_report_abs(dev,multitouch?ABS_MT_POSITION_X:ABS_X,(int)x);
	input_report_abs(dev,multitouch?ABS_MT_POSITION_Y:ABS_Y,(int)y);
}

int input_output_event(input_dev*dev,unsigned type,unsigned code,int value){
	int r;
	if(unlikely(!dev||type>EV_MAX||!(dev->evbit[type/64U]&BIT(type%64U))||
		(type!=EV_FF&&!input_test_capability(dev,type,code))))return ENOTSUP;
	if((r=input_device_get(dev))!=0)return r;
	if(type==EV_FF)r=input_ff_event(dev,type,code,value);
	else if(!dev->output_event)r=ENOTSUP;
	else if((type==EV_LED||type==EV_SND)&&(value!=0&&value!=1))r=EINVAL;
	else r=dev->output_event(dev,type,code,value);
	if(r==0&&type!=EV_FF)
		input_event(dev,type,code,value);
	input_device_put(dev);
	return r;
}

size_t input_fetch_events(input_dev*dev,input_event_data*events,size_t count){
	size_t done=0;
	uintn_t flags;
	if(unlikely(!dev||(!events&&count)))return 0;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	while(done<count&&dev->event_count){
		events[done++]=dev->events[dev->event_head];
		dev->event_head=(dev->event_head+1U)%INPUT_EVENT_QUEUE_LEN;
		dev->event_count--;
	}
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	return done;
}

void input_flush_events(input_dev*dev){
	uintn_t flags;
	if(!dev)return;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	dev->event_head=dev->event_count=0;
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
}

void*input_get_drvdata(input_dev*dev){
	return dev?dev->driver_data:NULL;
}

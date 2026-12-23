// SPDX-License-Identifier: LGPL-3.0-or-later
/* LEDs on ipcbus: /kernel/led/<name>. */

#define TAG "led-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/interaction/led.h>
#include<kernel/task/sync.h>

#define LED_BUS_PATH "/kernel/led"
// as the drivers' name buffers; escaped three to one, the path still fits
#define LED_NAME_MAX 63U
#define LED_PATH_MAX 256U

/*
 * The backlight's protocol: a reference count starting at 1, a removed flag
 * and a wait queue. Handlers and Changed sends take a reference and refuse
 * once removed; withdrawal waits for the last of them before it destroys
 * the members.
 */
struct led_object{
	led_device*led;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	bool removed;
	char name[LED_NAME_MAX+1];
	char path[LED_PATH_MAX];
	ipcbus_kproperty*info;
	ipcbus_kproperty*brightness;
	ipcbus_kproperty*trigger;
	ipcbus_kproperty*blink;
	ipcbus_kmethod*pattern;
	ipcbus_kchannel*changed;
};

static mutex led_bus_lock=mutex_initiator("led-ipcbus");
static spinlock led_publish_lock=spinlock_initiator;
static ipcbus_collection led_root;
static bool led_root_ready;

static struct led_object*led_object_get(led_device*led){
	struct led_object*object;
	uintn_t flags;
	if(!led)return NULL;
	flags=spinlock_lock_irqsave(&led_publish_lock);
	object=__atomic_load_n((struct led_object**)&led->ipcbus,__ATOMIC_ACQUIRE);
	if(!object)goto out;
	spinlock_lock(&object->ref_lock);
	if(object->removed){
		spinlock_unlock(&object->ref_lock);
		object=NULL;
		goto out;
	}
	object->refs++;
	spinlock_unlock(&object->ref_lock);
out:
	spinlock_unlock_irqrestore(&led_publish_lock,flags);
	return object;
}

/* A handler's reference to its own object, ENODEV once it is withdrawn. */
static int led_object_enter(struct led_object*object){
	int r=0;
	spinlock_lock(&object->ref_lock);
	if(object->removed)r=ENODEV;
	else object->refs++;
	spinlock_unlock(&object->ref_lock);
	return r;
}

static void led_object_put(struct led_object*object){
	bool wake=false,free_object=false;
	if(!object)return;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->ref_lock);
	if(wake)wait_queue_wake_all(&object->refs_wait);
	if(free_object)free(object);
}

static void led_write_node(ipcbus_writer*w,led_device*led){
	fdt*tree=led->node.fdt;
	const char*text;
	uint32_t color;
	int length;
	if(!tree||!*tree||led->node.node<0)return;
	if(!of_read_u32(&led->node,"color",&color)){
		ipcbus_write_key(w,"color");
		ipcbus_write_int(w,color);
	}
	if((text=fdt_getprop(*tree,led->node.node,"function",&length))&&length>0&&
		text[length-1]==0){
		ipcbus_write_key(w,"function");
		ipcbus_write_string(w,text);
	}
	if((text=fdt_getprop(*tree,led->node.node,"label",&length))&&length>0&&
		text[length-1]==0){
		ipcbus_write_key(w,"label");
		ipcbus_write_string(w,text);
	}
}

/* The pattern trigger is offered only with a default pattern the LED can run. */
static bool led_offers_pattern(led_device*led,const led_pattern_limits*limits){
	return led->default_pattern&&led->default_pattern_length&&limits->max_steps;
}

static int led_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct led_object*object=priv;
	led_device*led=object->led;
	led_pattern_limits limits;
	int r;
	(void)read;
	if((r=led_object_enter(object)))return r;
	(void)led_get_pattern_limits(led,&limits);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,object->name);
	ipcbus_write_key(w,"max_brightness");ipcbus_write_int(w,led->max_brightness);
	led_write_node(w,led);
	ipcbus_write_key(w,"triggers");
	ipcbus_write_array_begin(w);
	for(led_trigger t=LED_TRIGGER_NONE;t<=LED_TRIGGER_HEARTBEAT;t++)
		ipcbus_write_string(w,led_trigger_name(t));
	if(led_offers_pattern(led,&limits))ipcbus_write_string(w,led_trigger_name(LED_TRIGGER_PATTERN));
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"pattern");
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"max_steps");ipcbus_write_int(w,limits.max_steps);
	if(limits.max_steps){
		ipcbus_write_key(w,"min_interval_ms");ipcbus_write_int(w,limits.min_interval_ms);
		ipcbus_write_key(w,"max_interval_ms");ipcbus_write_int(w,limits.max_interval_ms);
		ipcbus_write_key(w,"uniform_intervals");ipcbus_write_bool(w,limits.uniform_intervals);
		ipcbus_write_key(w,"max_pause_intervals");ipcbus_write_int(w,limits.max_pause_intervals);
	}
	ipcbus_write_map_end(w);
	ipcbus_write_map_end(w);
	led_object_put(object);
	return w->error;
}

static int led_brightness_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct led_object*object=priv;
	unsigned value;
	int r;
	(void)read;
	if((r=led_object_enter(object)))return r;
	r=led_get_brightness(object->led,&value);
	if(r==ENODATA)r=ipcbus_write_null(w);
	else if(!r)r=ipcbus_write_int(w,value);
	led_object_put(object);
	return r;
}

static int led_brightness_review(ipcbus_kproperty*prop,ipcbus_view value,const ipcbus_sender*sender,void*priv){
	struct led_object*object=priv;
	int64_t brightness;
	int r;
	(void)prop;(void)sender;
	if(!value.at||ipcbus_view_type(value)!=IPCBUS_TYPE_INTEGER||!ipcbus_view_int(value,&brightness))return -EINVAL;
	if(brightness<0||brightness>(int64_t)object->led->max_brightness)return -EINVAL;
	if((r=led_object_enter(object)))return -r;
	r=led_set_brightness_manual(object->led,(unsigned)brightness);
	led_object_put(object);
	return -r;
}

static int led_trigger_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct led_object*object=priv;
	int r;
	(void)read;
	if((r=led_object_enter(object)))return r;
	r=ipcbus_write_string(w,led_trigger_name(led_get_trigger(object->led)));
	led_object_put(object);
	return r;
}

static int led_trigger_review(ipcbus_kproperty*prop,ipcbus_view value,const ipcbus_sender*sender,void*priv){
	struct led_object*object=priv;
	led_pattern_limits limits;
	led_trigger trigger;
	const char*name;
	int r;
	(void)prop;(void)sender;
	if(!value.at||!(name=ipcbus_view_string(value,NULL))||led_trigger_from_name(name,&trigger))return -EINVAL;
	if((r=led_object_enter(object)))return -r;
	if(trigger==LED_TRIGGER_PATTERN){
		(void)led_get_pattern_limits(object->led,&limits);
		if(!led_offers_pattern(object->led,&limits))r=ENOTSUP;
	}
	if(!r)r=led_set_trigger(object->led,trigger);
	led_object_put(object);
	return -r;
}

static int led_blink_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct led_object*object=priv;
	unsigned on,off;
	int r;
	(void)read;
	if((r=led_object_enter(object)))return r;
	led_get_blink(object->led,&on,&off);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"delay_on_ms");ipcbus_write_int(w,on);
	ipcbus_write_key(w,"delay_off_ms");ipcbus_write_int(w,off);
	ipcbus_write_map_end(w);
	led_object_put(object);
	return w->error;
}

static int led_blink_review(ipcbus_kproperty*prop,ipcbus_view value,const ipcbus_sender*sender,void*priv){
	struct led_object*object=priv;
	int64_t on,off;
	int r;
	(void)prop;(void)sender;
	if(!value.at||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
		!ipcbus_view_int(ipcbus_view_get(value,"delay_on_ms"),&on)||
		!ipcbus_view_int(ipcbus_view_get(value,"delay_off_ms"),&off)||
		on<1||off<1||on>10000||off>10000)return -EINVAL;
	if((r=led_object_enter(object)))return -r;
	r=led_set_blink(object->led,(unsigned)on,(unsigned)off);
	led_object_put(object);
	return -r;
}

/*
 * {steps: [{brightness, delta_ms}], repeat}, checked against the LED's
 * limits: 2 to max_steps steps, every delta at least 1 ms, the interval
 * (the second step's delta) in range, inner deltas equal to it when the
 * LED says so, the first and last within the pause bound. Written to the
 * core as pairs.
 */
static int led_pattern_parse(led_device*led,ipcbus_view request,const led_pattern_limits*limits,
	led_pattern**out,unsigned*out_count,int*out_repeat){
	ipcbus_view steps=ipcbus_view_get(request,"steps");
	int64_t repeat,brightness,delta,interval=0;
	led_pattern*pairs;
	size_t count;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||ipcbus_view_type(steps)!=IPCBUS_TYPE_ARRAY)return EINVAL;
	if(!ipcbus_view_int(ipcbus_view_get(request,"repeat"),&repeat)||(repeat!=1&&repeat!=-1))return EINVAL;
	count=ipcbus_view_count(steps);
	if(count<2||count>limits->max_steps)return EINVAL;
	if(!(pairs=malloc(count*2*sizeof(*pairs))))return ENOMEM;
	for(size_t i=0;i<count;i++){
		ipcbus_view step=ipcbus_view_at(steps,i);
		if(!ipcbus_view_int(ipcbus_view_get(step,"brightness"),&brightness)||
			!ipcbus_view_int(ipcbus_view_get(step,"delta_ms"),&delta)||
			brightness<0||brightness>(int64_t)led->max_brightness||delta<1||delta>UINT32_MAX)goto invalid;
		if(i==1)interval=delta;
		pairs[2*i]=(led_pattern){.brightness=(unsigned)brightness,.delta_t=(unsigned)delta};
		pairs[2*i+1]=(led_pattern){.brightness=(unsigned)brightness,.delta_t=0};
	}
	if(interval<limits->min_interval_ms||interval>limits->max_interval_ms)goto invalid;
	for(size_t i=1;i+1<count&&limits->uniform_intervals;i++)
		if(pairs[2*i].delta_t!=interval)goto invalid;
	if(pairs[0].delta_t>(uint64_t)limits->max_pause_intervals*interval||
		pairs[2*(count-1)].delta_t>(uint64_t)limits->max_pause_intervals*interval)goto invalid;
	*out=pairs;
	*out_count=count*2;
	*out_repeat=(int)repeat;
	return 0;
invalid:
	free(pairs);
	return EINVAL;
}

static int led_pattern_call(ipcbus_kcall*call,void*priv){
	struct led_object*object=priv;
	led_pattern_limits limits;
	led_pattern*pairs=NULL;
	unsigned count;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int repeat,r;
	if((r=led_object_enter(object)))return -r;
	if(led_get_pattern_limits(object->led,&limits)||!limits.max_steps)r=ENOTSUP;
	if(!r)r=led_pattern_parse(object->led,ipcbus_kcall_request(call),&limits,&pairs,&count,&repeat);
	if(!r)r=led_set_pattern(object->led,pairs,count,repeat);
	free(pairs);
	if(!r){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
		r=w.error;
		if(!r)r=ipcbus_writer_finish(&w,&data,&length);
		if(!r)r=ipcbus_kcall_reply(call,data,length);
		ipcbus_writer_fini(&w);
	}
	led_object_put(object);
	return r?-r:0;
}

void led_ipcbus_changed(led_device*led,const led_snapshot*snapshot){
	struct led_object*object=led_object_get(led);
	led_test_hooks*hooks;
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!object||!snapshot)goto out;
	if((hooks=__atomic_load_n(&led_test_hooks_active,__ATOMIC_ACQUIRE))&&hooks->changed_send)
		hooks->changed_send(led);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");ipcbus_write_int(&w,MIN(snapshot->sequence,(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"monotonic_ns");ipcbus_write_int(&w,MIN(snapshot->monotonic_ns,(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"brightness");
	if(snapshot->fault)ipcbus_write_null(&w);
	else ipcbus_write_int(&w,snapshot->brightness);
	ipcbus_write_key(&w,"fault");ipcbus_write_bool(&w,snapshot->fault);
	ipcbus_write_key(&w,"trigger");ipcbus_write_string(&w,led_trigger_name(snapshot->trigger));
	ipcbus_write_key(&w,"delay_on_ms");ipcbus_write_int(&w,snapshot->delay_on_ms);
	ipcbus_write_key(&w,"delay_off_ms");ipcbus_write_int(&w,snapshot->delay_off_ms);
	if(snapshot->trigger==LED_TRIGGER_PATTERN&&snapshot->pattern){
		ipcbus_write_key(&w,"pattern");
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"generation");
		ipcbus_write_int(&w,MIN(snapshot->pattern_generation,(uint64_t)INT64_MAX));
		ipcbus_write_key(&w,"steps");
		ipcbus_write_array_begin(&w);
		for(unsigned i=0;i+1<snapshot->pattern_count;i+=2){
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"brightness");ipcbus_write_int(&w,snapshot->pattern[i].brightness);
			ipcbus_write_key(&w,"delta_ms");ipcbus_write_int(&w,snapshot->pattern[i].delta_t);
			ipcbus_write_map_end(&w);
		}
		ipcbus_write_array_end(&w);
		ipcbus_write_key(&w,"repeat");ipcbus_write_int(&w,snapshot->pattern_repeat);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&object->changed)
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
out:
	led_object_put(object);
}

static int led_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&led_bus_lock);
	if(!led_root_ready&&!(r=ipcbus_collection_init(&led_root,LED_BUS_PATH)))led_root_ready=true;
	mutex_unlock(&led_bus_lock);
	return r;
}

static void led_members_destroy(struct led_object*object){
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kmethod_destroy(object->pattern);object->pattern=NULL;
	ipcbus_kproperty_destroy(object->blink);object->blink=NULL;
	ipcbus_kproperty_destroy(object->trigger);object->trigger=NULL;
	ipcbus_kproperty_destroy(object->brightness);object->brightness=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
}

/* A failure is logged and leaves the LED registered and usable, without an object. */
void led_ipcbus_register(led_device*led){
	struct led_object*object=NULL;
	bool added=false;
	int r;
	if(!led||!led->name)return;
	if(strlen(led->name)>LED_NAME_MAX){r=ENAMETOOLONG;goto fail;}
	if((r=led_root_prepare()))goto fail;
	if(!(object=zalloc(sizeof(*object)))){r=ENOMEM;goto fail;}
	object->led=led;
	object->refs=1;
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("led-ipcbus-refs");
	strlcpy(object->name,led->name,sizeof(object->name));
	if((r=kobject_bus_path(object->path,sizeof(object->path),LED_BUS_PATH,object->name)))goto fail;
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",IPCBUS_PROP_READONLY,0444,
		NULL,led_info_read,object,&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Brightness",IPCBUS_PROP_REVIEW,0644,
		led_brightness_review,led_brightness_read,object,&object->brightness);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Trigger",IPCBUS_PROP_REVIEW,0644,
		led_trigger_review,led_trigger_read,object,&object->trigger);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Blink",IPCBUS_PROP_REVIEW,0644,
		led_blink_review,led_blink_read,object,&object->blink);
	if(!r)r=ipcbus_kmethod_create_group(object->path,"Pattern",0,0,0700,led_pattern_call,object,&object->pattern);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",0444,&object->changed);
	if(r)goto fail;
	if((r=ipcbus_collection_add(&led_root,object->path,1)))goto fail;
	added=true;
	__atomic_store_n((struct led_object**)&led->ipcbus,object,__ATOMIC_RELEASE);
	return;
fail:
	if(object){
		if(added)ipcbus_collection_remove(&led_root,object->path);
		led_members_destroy(object);
		free(object);
	}
	log_warn("led ipcbus: cannot publish %s: %s",led->name,strerror(r));
}

/*
 * Detach, mark removed, leave the collection, wait for handlers and sends
 * in flight, and only then destroy the members. Called before the LED's
 * locks are taken, so a handler waiting on them finishes first.
 */
void led_ipcbus_unregister(led_device*led){
	struct led_object*object;
	uintn_t flags;
	if(!led)return;
	flags=spinlock_lock_irqsave(&led_publish_lock);
	object=__atomic_exchange_n((struct led_object**)&led->ipcbus,NULL,__ATOMIC_ACQ_REL);
	if(!object){
		spinlock_unlock_irqrestore(&led_publish_lock,flags);
		return;
	}
	spinlock_lock(&object->ref_lock);
	object->removed=true;
	spinlock_unlock(&object->ref_lock);
	spinlock_unlock_irqrestore(&led_publish_lock,flags);
	ipcbus_collection_remove(&led_root,object->path);
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
	led_members_destroy(object);
	led_object_put(object);
}

REGISTER_IPCBUS_NAMESPACE(led,LED_BUS_PATH,led_root_prepare);

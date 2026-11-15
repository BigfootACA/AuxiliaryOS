// SPDX-License-Identifier: GPL-2.0-or-later
/* Infrared remote-control objects and transmit sessions on ipcbus. */

#define TAG "rc-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include"rc-core.h"

#define RC_BUS_PATH "/kernel/input/rc"
#define RC_SESSION_NAME "session"
#define RC_EVENT_CAPACITY 64U
#define RC_SESSION_PATH_MAX 160U

typedef struct rc_session_event{
	uint64_t monotonic_ns;
	uint64_t scancode;
	uint64_t sequence;
	uint32_t duration_us;
	uint32_t protocol;
	uint16_t flags;
	bool pulse;
	bool has_scancode;
}rc_session_event;

struct rc_session{
	struct rc_ipcbus_object*object;
	struct rc_session*next;
	ipcbus_kwatch*watch;
	ipcbus_kchannel*events;
	ipcbus_kproperty*owner_bus_prop;
	ipcbus_kproperty*state;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*transmit;
	ipcbus_kmethod*close;
	rc_session_event queue[RC_EVENT_CAPACITY];
	work_struct wake_work;
	work_struct destroy_work;
	char path[RC_SESSION_PATH_MAX];
	uint64_t instance;
	uint64_t owner_bus;
	uint64_t sequence;
	unsigned head;
	unsigned tail;
	uint64_t dropped;
	bool closed;
	bool stopping;
	bool wake_pending;
	bool destroying;
	bool destroy_queued;
};

struct rc_ipcbus_object{
	rc_dev*rc;
	struct rc_session*sessions;
	spinlock lock;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t instance;
	char path[64];
	ipcbus_kproperty*device;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*configuration;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*open;
	bool removed;
};

static spinlock rc_pointer_lock=spinlock_initiator;
static mutex rc_root_lock=mutex_initiator("rc-ipcbus-root");
static workqueue*rc_event_wq,*rc_destroy_wq;
static ipcbus_collection rc_root;
static uint64_t next_instance,next_session,next_object;
static bool rc_root_ready;

static int rc_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&rc_root_lock);
	if(!rc_root_ready){
		if(!(r=ipcbus_collection_init(&rc_root,RC_BUS_PATH)))
			rc_root_ready=true;
	}
	mutex_unlock(&rc_root_lock);
	return r;
}

static void rc_object_get(struct rc_ipcbus_object*object){
	spinlock_lock(&object->ref_lock);
	object->refs++;
	spinlock_unlock(&object->ref_lock);
}

static void rc_object_put(struct rc_ipcbus_object*object){
	bool wake=false,free_object=false;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->ref_lock);
	if(wake)wait_queue_wake_all(&object->refs_wait);
	if(free_object)free(object);
}

static void rc_object_wait_sessions(struct rc_ipcbus_object*object){
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,
			&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
}

static int rc_property_string_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;
	return ipcbus_write_string(w,priv);
}

static const char*rc_mode_name(uint32_t mode){
	if(mode==LIRC_MODE_MODE2)return "raw";
	if(mode==LIRC_MODE_SCANCODE)return "scancode";
	if(mode==LIRC_MODE_PULSE)return "pulse";
	return NULL;
}

static int rc_mode_parse(const char*name,uint32_t*mode){
	if(!name||!mode)return EINVAL;
	if(!strcmp(name,"raw"))*mode=LIRC_MODE_MODE2;
	else if(!strcmp(name,"scancode"))*mode=LIRC_MODE_SCANCODE;
	else if(!strcmp(name,"pulse"))*mode=LIRC_MODE_PULSE;
	else return EINVAL;
	return 0;
}

static int rc_object_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct rc_ipcbus_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,object->instance);
}

static int rc_write_info(ipcbus_writer*w,rc_dev*rc){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,rc->device_name);
	ipcbus_write_key(w,"protocols");ipcbus_write_array_begin(w);
	ipcbus_write_string(w,"raw");
	if(rc->protocols&RC_PROTOCOL_MASK(RC_PROTO_NEC))
		ipcbus_write_string(w,"nec");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"can_receive");ipcbus_write_bool(w,rc->can_receive);
	ipcbus_write_key(w,"can_transmit");ipcbus_write_bool(w,rc->can_transmit);
	ipcbus_write_map_end(w);
	return w->error;
}

static int rc_object_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct rc_ipcbus_object*object=priv;
	(void)read;
	return rc_write_info(w,object->rc);
}

static int rc_write_configuration(ipcbus_writer*w,rc_dev*rc){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"protocol");
	ipcbus_write_string(w,rc_protocol_name(rc->protocol));
	ipcbus_write_key(w,"carrier_hz");ipcbus_write_int(w,rc->carrier_hz);
	ipcbus_write_key(w,"duty_percent");ipcbus_write_int(w,rc->duty_percent);
	ipcbus_write_key(w,"timeout_us");ipcbus_write_int(w,rc->timeout_us);
	ipcbus_write_key(w,"receive_mode");
	ipcbus_write_string(w,rc_mode_name(rc->receive_mode));
	ipcbus_write_key(w,"transmit_mode");
	ipcbus_write_string(w,rc_mode_name(rc->transmit_mode));
	ipcbus_write_key(w,"transmitter_mask");
	ipcbus_write_int(w,rc->transmitter_mask);
	ipcbus_write_map_end(w);
	return w->error;
}

static int rc_object_configuration_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct rc_ipcbus_object*object=priv;
	int r;
	(void)read;
	if((r=mutex_lock_uninterruptible(&object->rc->lock)))return r;
	r=rc_write_configuration(w,object->rc);
	mutex_unlock(&object->rc->lock);
	return r;
}

static int rc_object_configuration_review(ipcbus_kproperty*prop,
	ipcbus_view value,const ipcbus_sender*sender,void*priv){
	struct rc_ipcbus_object*object=priv;
	rc_dev*rc=object->rc;
	ipcbus_view field;
	uint32_t protocol,carrier,duty,timeout,receive,transmit,mask;
	int64_t number;
	int r;
	(void)prop;(void)sender;
	if(!value.at||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return EINVAL;
	if((r=mutex_lock(&rc->lock))!=0)return r;
	protocol=rc->protocol;
	carrier=rc->carrier_hz;
	duty=rc->duty_percent;
	timeout=rc->timeout_us;
	receive=rc->receive_mode;
	transmit=rc->transmit_mode;
	mask=rc->transmitter_mask;
	mutex_unlock(&rc->lock);
	if((field=ipcbus_view_get(value,"protocol")).at){
		if((r=rc_protocol_parse(ipcbus_view_string(field,NULL),&protocol)))
			return -r;
	}
	if((field=ipcbus_view_get(value,"carrier_hz")).at){
		if(!ipcbus_view_int(field,&number)||number<1||number>UINT32_MAX)
			return -EINVAL;
		carrier=(uint32_t)number;
	}
	if((field=ipcbus_view_get(value,"duty_percent")).at){
		if(!ipcbus_view_int(field,&number)||number<1||number>=100)
			return -EINVAL;
		duty=(uint32_t)number;
	}
	if((field=ipcbus_view_get(value,"timeout_us")).at){
		if(!ipcbus_view_int(field,&number)||number<1||number>UINT32_MAX)
			return -EINVAL;
		timeout=(uint32_t)number;
	}
	if((field=ipcbus_view_get(value,"receive_mode")).at){
		if((r=rc_mode_parse(ipcbus_view_string(field,NULL),&receive)))
			return -r;
	}
	if((field=ipcbus_view_get(value,"transmit_mode")).at){
		if((r=rc_mode_parse(ipcbus_view_string(field,NULL),&transmit)))
			return -r;
	}
	if((field=ipcbus_view_get(value,"transmitter_mask")).at){
		if(!ipcbus_view_int(field,&number)||number<1||number>UINT32_MAX)
			return -EINVAL;
		mask=(uint32_t)number;
	}
	r=rc_config_set(rc,protocol,carrier,duty,timeout,receive,transmit,mask);
	return r?-r:0;
}

static void rc_write_capabilities(ipcbus_writer*w,const char*const*properties,
	size_t nproperties,const char*const*writable,size_t nwritable,
	const char*const*methods,size_t nmethods,const char*const*channels,
	size_t nchannels){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nproperties;i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nwritable;i++)ipcbus_write_string(w,writable[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nmethods;i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nchannels;i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");
	ipcbus_write_int(w,RC_MAX_DURATIONS*sizeof(uint32_t));
	ipcbus_write_map_end(w);
}

static int rc_object_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	static const char*const properties[]={
		"Device","Instance","Info","Configuration","Capabilities",
	};
	static const char*const writable[]={"Configuration"};
	static const char*const methods[]={"Open"};
	(void)read;(void)priv;
	rc_write_capabilities(w,properties,ARRAY_SIZE(properties),writable,
		ARRAY_SIZE(writable),methods,ARRAY_SIZE(methods),NULL,0);
	return w->error;
}

static int rc_session_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct rc_session*session=priv;
	struct rc_ipcbus_object*object=session->object;
	unsigned queued=0;
	spinlock_lock(&object->lock);
	for(unsigned at=session->tail;at!=session->head;
	    at=(at+1U)%RC_EVENT_CAPACITY)queued++;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"queued_events");ipcbus_write_int(w,queued);
	ipcbus_write_key(w,"dropped_events");ipcbus_write_int(w,session->dropped);
	ipcbus_write_key(w,"sequence");ipcbus_write_int(w,session->sequence);
	ipcbus_write_key(w,"active");
	ipcbus_write_bool(w,!session->closed&&!object->removed);
	ipcbus_write_map_end(w);
	spinlock_unlock(&object->lock);
	(void)read;
	return w->error;
}

static int rc_session_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	static const char*const properties[]={
		"OwnerBus","State","Capabilities",
	};
	static const char*const methods[]={"Transmit","Close"};
	static const char*const channels[]={"Events"};
	(void)read;(void)priv;
	rc_write_capabilities(w,properties,ARRAY_SIZE(properties),NULL,0,
		methods,ARRAY_SIZE(methods),channels,ARRAY_SIZE(channels));
	return w->error;
}

static int rc_session_enter(struct rc_session*session,ipcbus_kcall*call,
	rc_dev**out){
	struct rc_ipcbus_object*object=session->object;
	int r=0;
	spinlock_lock(&object->lock);
	if(ipcbus_kcall_bus(call)!=session->owner_bus)r=EACCES;
	else if(session->closed)r=ESTALE;
	else if(object->removed||!object->rc)r=ENODEV;
	else if(!object->rc->registered)r=ENODEV;
	else *out=object->rc;
	spinlock_unlock(&object->lock);
	return r;
}

static int rc_session_transmit_call(ipcbus_kcall*call,void*priv){
	struct rc_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view durations=ipcbus_view_get(request,"durations_us");
	ipcbus_view carrier_view=ipcbus_view_get(request,"carrier_hz");
	ipcbus_view duty_view=ipcbus_view_get(request,"duty_percent");
	uint32_t*durations_us=NULL;
	uint32_t carrier,duty;
	const void*data;
	size_t length,count;
	ipcbus_writer w;
	rc_dev*rc;
	int64_t value;
	int r;
	if((r=rc_session_enter(session,call,&rc)))return -r;
	count=ipcbus_view_count(durations);
	if(!count||count>RC_MAX_DURATIONS||(count&1U))return -EINVAL;
	if(!(durations_us=malloc(count*sizeof(*durations_us))))return -ENOMEM;
	for(size_t i=0;i<count;i++){
		if(!ipcbus_view_int(ipcbus_view_at(durations,i),&value)||value<1||
		   value>RC_MAX_DURATION_US){r=EINVAL;goto out;}
		durations_us[i]=(uint32_t)value;
	}
	carrier=0;
	duty=0;
	if(carrier_view.at){
		if(!ipcbus_view_int(carrier_view,&value)||value<1||
		   value>UINT32_MAX){r=EINVAL;goto out;}
		carrier=(uint32_t)value;
	}
	if(duty_view.at){
		if(!ipcbus_view_int(duty_view,&value)||value<1||value>=100){
			r=EINVAL;
			goto out;
		}
		duty=(uint32_t)value;
	}
	if(!rc->can_transmit){r=EOPNOTSUPP;goto out;}
	r=rc_transmit(rc,durations_us,count,carrier_view.at?&carrier:NULL,
		duty_view.at?&duty:NULL);
	if(r==ENODEV)r=EOPNOTSUPP;
	if(r)goto out;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"completed");ipcbus_write_int(&w,count);
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
out:
	free(durations_us);
	return r?-r:0;
}

static void rc_session_free(struct rc_session*session){
	struct rc_ipcbus_object*object=session->object;
	struct rc_session**link;
	if(!session)return;
	ipcbus_kwatch_cancel(session->watch);session->watch=NULL;
	spinlock_lock(&object->lock);
	for(link=&object->sessions;*link&&*link!=session;link=&(*link)->next);
	if(*link==session)*link=session->next;
	spinlock_unlock(&object->lock);
	ipcbus_kmethod_destroy(session->close);session->close=NULL;
	ipcbus_kmethod_destroy(session->transmit);session->transmit=NULL;
	ipcbus_kproperty_destroy(session->capabilities);
	session->capabilities=NULL;
	ipcbus_kproperty_destroy(session->state);session->state=NULL;
	ipcbus_kproperty_destroy(session->owner_bus_prop);
	session->owner_bus_prop=NULL;
	ipcbus_kchannel_destroy(session->events);session->events=NULL;
	rc_object_put(object);
	free(session);
}

static void rc_session_destroy(struct rc_session*session){
	if(!session)return;
	(void)cancel_work_sync(&session->wake_work);
	(void)cancel_work_sync(&session->destroy_work);
	rc_session_free(session);
}

static void rc_session_destroy_work(work_struct*work){
	struct rc_session*session=container_of_work(work,struct rc_session,
		destroy_work);
	(void)cancel_work_sync(&session->wake_work);
	rc_session_free(session);
}

static void rc_session_queue_destroy(struct rc_session*session){
	if(!session||__atomic_exchange_n(&session->destroy_queued,true,
	   __ATOMIC_ACQ_REL))return;
	__atomic_store_n(&session->stopping,true,__ATOMIC_RELEASE);
	__atomic_store_n(&session->destroying,true,__ATOMIC_RELEASE);
	(void)queue_work(rc_destroy_wq?rc_destroy_wq:system_wq,
		&session->destroy_work);
}

static int rc_session_close_call(ipcbus_kcall*call,void*priv){
	struct rc_session*session=priv;
	struct rc_ipcbus_object*object=session->object;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	if(ipcbus_kcall_bus(call)!=session->owner_bus)return -EACCES;
	spinlock_lock(&object->lock);
	session->closed=true;
	spinlock_unlock(&object->lock);
	rc_session_queue_destroy(session);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static void rc_session_gone(uint64_t bus,void*priv){
	struct rc_session*session=priv;
	struct rc_ipcbus_object*object=session->object;
	(void)bus;
	spinlock_lock(&object->lock);
	session->closed=true;
	spinlock_unlock(&object->lock);
	rc_session_queue_destroy(session);
}

static void rc_session_wake_work(work_struct*work){
	struct rc_session*session=container_of_work(work,struct rc_session,
		wake_work);
	struct rc_ipcbus_object*object=session->object;
	for(;;){
		rc_session_event event;
		ipcbus_writer w;
		const void*data;
		size_t length;
		spinlock_lock(&object->lock);
		if(session->closed||session->stopping||
		   session->tail==session->head){
			session->wake_pending=false;
			spinlock_unlock(&object->lock);
			break;
		}
		event=session->queue[session->tail];
		session->tail=(session->tail+1U)%RC_EVENT_CAPACITY;
		spinlock_unlock(&object->lock);
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"sequence");ipcbus_write_int(&w,event.sequence);
		ipcbus_write_key(&w,"monotonic_ns");
		ipcbus_write_int(&w,event.monotonic_ns);
		ipcbus_write_key(&w,"pulse");ipcbus_write_bool(&w,event.pulse);
		ipcbus_write_key(&w,"duration_us");
		ipcbus_write_int(&w,event.duration_us);
		if(event.has_scancode){
			ipcbus_write_key(&w,"scancode");
			ipcbus_write_int(&w,event.scancode);
			ipcbus_write_key(&w,"protocol");
			ipcbus_write_string(&w,rc_protocol_name(event.protocol));
			ipcbus_write_key(&w,"repeat");
			ipcbus_write_bool(&w,!!(event.flags&
				LIRC_SCANCODE_FLAG_REPEAT));
		}
		ipcbus_write_map_end(&w);
		if(!ipcbus_writer_finish(&w,&data,&length))
			(void)ipcbus_kchannel_send(session->events,data,length);
		ipcbus_writer_fini(&w);
	}
}

static void rc_publish(struct rc_ipcbus_object*object,
	const rc_session_event*event){
	struct rc_session*session;
	spinlock_lock(&object->lock);
	for(session=object->sessions;session;session=session->next){
		unsigned next;
		rc_session_event queued=*event;
		if(session->closed||session->stopping)continue;
		next=(session->head+1U)%RC_EVENT_CAPACITY;
		if(next==session->tail){
			session->dropped++;
			continue;
		}
		queued.sequence=++session->sequence;
		session->queue[session->head]=queued;
		session->head=next;
		if(!session->wake_pending){
			session->wake_pending=true;
			if(!queue_work(rc_event_wq?rc_event_wq:system_wq,
			   &session->wake_work)){
				session->wake_pending=false;
				session->head=(session->head+RC_EVENT_CAPACITY-1U)%
					RC_EVENT_CAPACITY;
			}
		}
	}
	spinlock_unlock(&object->lock);
}

void rc_ipcbus_raw(rc_dev*rc,uint64_t sequence,uint64_t monotonic_ns,
	bool pulse,uint32_t duration_us){
	struct rc_ipcbus_object*object;
	rc_session_event event={
		.monotonic_ns=monotonic_ns,
		.sequence=sequence,
		.duration_us=duration_us,
		.pulse=pulse,
	};
	(void)sequence;
	if(!rc)return;
	spinlock_lock(&rc_pointer_lock);
	object=rc->ipcbus;
	if(object)rc_object_get(object);
	spinlock_unlock(&rc_pointer_lock);
	if(!object)return;
	rc_publish(object,&event);
	rc_object_put(object);
}

void rc_ipcbus_scancode(rc_dev*rc,uint64_t sequence,uint64_t monotonic_ns,
	uint16_t flags,uint32_t protocol,uint64_t scancode,uint32_t duration_us){
	struct rc_ipcbus_object*object;
	rc_session_event event={
		.monotonic_ns=monotonic_ns,
		.scancode=scancode,
		.sequence=sequence,
		.duration_us=duration_us,
		.protocol=protocol,
		.flags=flags,
		.pulse=true,
		.has_scancode=true,
	};
	(void)sequence;
	if(!rc)return;
	spinlock_lock(&rc_pointer_lock);
	object=rc->ipcbus;
	if(object)rc_object_get(object);
	spinlock_unlock(&rc_pointer_lock);
	if(!object)return;
	rc_publish(object,&event);
	rc_object_put(object);
}

static int rc_session_methods_create(struct rc_session*session){
	int r;
	r=ipcbus_kmethod_create_group(session->path,"Transmit",0,0,0700,rc_session_transmit_call,session,&session->transmit);
	if(r)return r;
	return ipcbus_kmethod_create_group(session->path,"Close",0,0,0700,rc_session_close_call,session,&session->close);
}

static int rc_session_create(struct rc_ipcbus_object*object,ipcbus_kcall*call){
	struct rc_session*session=NULL;
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t instance,bus=ipcbus_kcall_bus(call);
	int r;
	if(!(session=zalloc(sizeof(*session))))return -ENOMEM;
	INIT_WORK(&session->wake_work,rc_session_wake_work);
	INIT_WORK(&session->destroy_work,rc_session_destroy_work);
	session->owner_bus=bus;
	session->object=object;
	rc_object_get(object);
	do{
		instance=__atomic_add_fetch(&next_session,1,__ATOMIC_ACQ_REL);
	}while(!instance);
	session->instance=instance;
	if(snprintf(session->path,sizeof(session->path),"%s/"RC_SESSION_NAME
	   "/%llx",object->path,(unsigned long long)instance)>=
	   (int)sizeof(session->path)){
		r=ENAMETOOLONG;
		goto fail;
	}
	if((r=ipcbus_kchannel_create_mode(session->path,"Events",0400,
	   &session->events)))goto fail;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,bus);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kproperty_create_mode(session->path,"OwnerBus",
		IPCBUS_PROP_READONLY,0400,data,length,NULL,NULL,
		&session->owner_bus_prop);
	ipcbus_writer_fini(&w);
	if(r)goto fail;
	if((r=ipcbus_kproperty_create_lazy(session->path,"State",
	   IPCBUS_PROP_READONLY,0400,NULL,rc_session_state_read,session,
	   &session->state)))goto fail;
	if((r=ipcbus_kproperty_create_lazy(session->path,"Capabilities",
	   IPCBUS_PROP_READONLY,0400,NULL,rc_session_capabilities_read,session,
	   &session->capabilities)))goto fail;
	if((r=rc_session_methods_create(session)))goto fail;
	ipcbus_kproperty_set_owner_bus(session->owner_bus_prop,bus);
	ipcbus_kproperty_set_owner_bus(session->state,bus);
	ipcbus_kproperty_set_owner_bus(session->capabilities,bus);
	ipcbus_kchannel_set_owner_bus(session->events,bus);
	ipcbus_kmethod_set_owner_bus(session->transmit,bus);
	ipcbus_kmethod_set_owner_bus(session->close,bus);
	spinlock_lock(&object->lock);
	if(object->removed){
		spinlock_unlock(&object->lock);
		r=ENODEV;
		goto fail;
	}
	session->next=object->sessions;
	object->sessions=session;
	spinlock_unlock(&object->lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,session->path);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,session->instance);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	if(!r)r=ipcbus_kcall_watch_bus(call,rc_session_gone,session,
		&session->watch);
	ipcbus_writer_fini(&w);
	if(r==EINVAL)r=0;
	if(r){
		spinlock_lock(&object->lock);
		session->closed=true;
		spinlock_unlock(&object->lock);
		rc_session_queue_destroy(session);
	}
	return -r;
fail:
	rc_session_destroy(session);
	return -r;
}

static int rc_object_open_call(ipcbus_kcall*call,void*priv){
	struct rc_ipcbus_object*object=priv;
	if(!object->rc||!object->rc->registered)return -ENODEV;
	return rc_session_create(object,call);
}

static void rc_object_members_destroy(struct rc_ipcbus_object*object){
	ipcbus_kmethod_destroy(object->open);object->open=NULL;
	ipcbus_kproperty_destroy(object->capabilities);
	object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->configuration);
	object->configuration=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
	ipcbus_kproperty_destroy(object->instance_prop);object->instance_prop=NULL;
	ipcbus_kproperty_destroy(object->device);object->device=NULL;
}

static int rc_object_create(rc_dev*rc){
	struct rc_ipcbus_object*object;
	uint64_t instance;
	int r=0;
	if(!(object=zalloc(sizeof(*object))))return ENOMEM;
	spinlock_init(&object->lock);
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("rc-ipcbus-refs");
	object->refs=1;
	object->rc=rc;
	object->instance=instance=__atomic_add_fetch(&next_instance,1,
		__ATOMIC_ACQ_REL);
	if(snprintf(object->path,sizeof(object->path),RC_BUS_PATH"/%llu",
	   (unsigned long long)__atomic_add_fetch(&next_object,1,
	   __ATOMIC_ACQ_REL))>=(int)sizeof(object->path)){
		free(object);
		return ENAMETOOLONG;
	}
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Device",
		IPCBUS_PROP_READONLY,0444,NULL,rc_property_string_read,
		object->path,&object->device);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Instance",
		IPCBUS_PROP_READONLY,0444,NULL,rc_object_instance_read,object,
		&object->instance_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,rc_object_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Configuration",
		IPCBUS_PROP_REVIEW,0640,rc_object_configuration_review,
		rc_object_configuration_read,object,&object->configuration);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Capabilities",
		IPCBUS_PROP_READONLY,0444,NULL,rc_object_capabilities_read,object,
		&object->capabilities);
	if(!r)r=ipcbus_kmethod_create_group(object->path,"Open",0,0,0700,rc_object_open_call,object,&object->open);
	if(r)goto fail;
	if((r=ipcbus_collection_add(&rc_root,object->path,
	   (uint32_t)instance)))goto fail;
	spinlock_lock(&rc_pointer_lock);
	if(rc->ipcbus)r=EEXIST;
	else rc->ipcbus=object;
	spinlock_unlock(&rc_pointer_lock);
	if(r){
		ipcbus_collection_remove(&rc_root,object->path);
		goto fail;
	}
	return 0;
fail:
	rc_object_members_destroy(object);
	free(object);
	return r;
}

int rc_ipcbus_connect(rc_dev*rc){
	int r;
	if(!rc)return EINVAL;
	if((r=rc_root_prepare()))return r;
	return rc_object_create(rc);
}

int rc_ipcbus_path(rc_dev*rc,char*buffer,size_t size){
	struct rc_ipcbus_object*object;
	int r=0;
	if(!rc||!buffer||!size)return EINVAL;
	spinlock_lock(&rc_pointer_lock);
	object=rc->ipcbus;
	if(!object)r=ENOENT;
	else if(strlen(object->path)>=size)r=ENAMETOOLONG;
	else strcpy(buffer,object->path);
	spinlock_unlock(&rc_pointer_lock);
	return r;
}

void rc_ipcbus_disconnect(rc_dev*rc){
	struct rc_ipcbus_object*object;
	struct rc_session*session;
	if(!rc)return;
	spinlock_lock(&rc_pointer_lock);
	object=rc->ipcbus;
	rc->ipcbus=NULL;
	spinlock_unlock(&rc_pointer_lock);
	if(!object)return;
	spinlock_lock(&object->lock);
	object->removed=true;
	for(session=object->sessions;session;session=session->next){
		session->closed=true;
		rc_session_queue_destroy(session);
	}
	spinlock_unlock(&object->lock);
	ipcbus_collection_remove(&rc_root,object->path);
	rc_object_members_destroy(object);
	rc_object_wait_sessions(object);
	spinlock_lock(&object->lock);
	object->rc=NULL;
	spinlock_unlock(&object->lock);
	rc_object_put(object);
}

static void rc_ipcbus_init(void){
	rc_event_wq=alloc_ordered_workqueue("rc-ipcbus-events",0);
	rc_destroy_wq=alloc_ordered_workqueue("rc-ipcbus-destroy",0);
	if(!rc_event_wq||!rc_destroy_wq)
		log_error("remote-control ipcbus work queues unavailable");
}

REGISTER_IPCBUS_NAMESPACE(rc,RC_BUS_PATH,rc_root_prepare);
REGISTER_TASK_INIT(rc_ipcbus_init);

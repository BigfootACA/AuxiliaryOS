// SPDX-License-Identifier: GPL-2.0-or-later
/* RTC time and alarm state on ipcbus. */

#define TAG "rtc-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/power/suspend.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/rtc.h>

#define RTC_BUS_PATH "/kernel/rtc"
#define RTC_PATH_MAX 160U

struct rtc_object{
	device*dev;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t instance;
	uint64_t generation;
	uint64_t sequence;
	char path[RTC_PATH_MAX];
	ipcbus_kproperty*device_prop;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*time_prop;
	ipcbus_kproperty*alarm_prop;
	ipcbus_kproperty*capabilities;
	ipcbus_kchannel*changed;
	ipcbus_kchannel*alarms;
	ipcbus_kmethod*set_time;
	ipcbus_kmethod*set_alarm;
#ifdef CONFIG_SELFTEST
	ipcbus_kmethod*test_set_time_error;
#endif
	bool removed;
	work_struct alarm_work;
	wake_source*alarm_source;
	uint64_t alarm_event;
	spinlock alarm_event_lock;
	uint64_t alarm_event_generation;
	int64_t alarm_event_unix_sec;
	bool alarm_event_have_time;
};

static mutex rtc_ipcbus_lock=mutex_initiator("rtc-ipcbus");
static spinlock rtc_publish_lock=spinlock_initiator;
static ipcbus_collection rtc_root;
static struct rtc_object*rtc_object;
static bool rtc_root_ready;
static uint64_t rtc_serial;
static workqueue*rtc_event_wq;
static void(*rtc_publish_test_hook)(void*);
static void*rtc_publish_test_priv;

void rtc_ipcbus_test_set_publish_hook(void(*hook)(void*),void*priv){
	rtc_publish_test_hook=hook;
	rtc_publish_test_priv=priv;
}

static struct rtc_object*rtc_object_get(void){
	struct rtc_object*object;
	uintn_t flags,publish_flags=spinlock_lock_irqsave(&rtc_publish_lock);
	object=__atomic_load_n(&rtc_object,__ATOMIC_ACQUIRE);
	if(!object)goto out;
	flags=spinlock_lock_irqsave(&object->ref_lock);
	if(object->removed){
		spinlock_unlock_irqrestore(&object->ref_lock,flags);
		object=NULL;
		goto out;
	}
	object->refs++;
	spinlock_unlock_irqrestore(&object->ref_lock,flags);
out:
	spinlock_unlock_irqrestore(&rtc_publish_lock,publish_flags);
	return object;
}

static void rtc_object_put(struct rtc_object*object){
	bool free_object=false;
	if(!object)return;
	uintn_t flags=spinlock_lock_irqsave(&object->ref_lock);
	if(!--object->refs)free_object=true;
	/* Under the lock: once it is free the removal may see the count and free the object. */
	else if(object->removed&&object->refs==1)wait_queue_wake_all(&object->refs_wait);
	spinlock_unlock_irqrestore(&object->ref_lock,flags);
	if(free_object)free(object);
}

static bool rtc_same_device(struct rtc_object*object,device*dev){
	bool same;
	uintn_t flags=spinlock_lock_irqsave(&object->ref_lock);
	same=!object->removed&&object->dev==dev;
	spinlock_unlock_irqrestore(&object->ref_lock,flags);
	return same;
}

static int rtc_device_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct rtc_object*object=priv;
	char path[RTC_PATH_MAX];
	(void)read;
	if(!object->dev||kobject_bus_path(path,sizeof(path),
	   "/kernel/device",object->dev->id))return ENODATA;
	return ipcbus_write_string(w,path);
}

static int rtc_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct rtc_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,object->instance);
}

static int rtc_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct rtc_object*object=priv;
	rtc_info info;
	int r;
	(void)read;
	if(!rtc_same_device(object,rtc_device_get()))return ENODEV;
	if((r=rtc_info_get(&info)))return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,object->dev->id);
	ipcbus_write_key(w,"range_min_sec");
	ipcbus_write_int(w,info.can_set_alarm?info.alarm_range_min_sec:0);
	ipcbus_write_key(w,"range_max_sec");
	ipcbus_write_int(w,info.can_set_alarm?info.alarm_range_max_sec:0);
	ipcbus_write_key(w,"horizon_sec");
	ipcbus_write_int(w,info.can_set_alarm?(int64_t)info.alarm_horizon_sec:0);
	ipcbus_write_key(w,"has_alarm");ipcbus_write_bool(w,info.can_read_alarm);
	ipcbus_write_map_end(w);
	return w->error;
}

static int rtc_time_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct rtc_object*object=priv;
	timespec time={0};
	int r;
	(void)read;
	if(!rtc_same_device(object,rtc_device_get()))return ENODEV;
	r=rtc_read_time(&time);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"unix_sec");
	ipcbus_write_int(w,MIN((int64_t)time.tv_sec,(int64_t)INT64_MAX));
	ipcbus_write_key(w,"nsec");ipcbus_write_int(w,time.tv_nsec);
	ipcbus_write_key(w,"sample_ns");
	ipcbus_write_int(w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(w,"valid");ipcbus_write_bool(w,!r);
	ipcbus_write_map_end(w);
	return w->error;
}

static int rtc_alarm_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct rtc_object*object=priv;
	rtc_alarm alarm;
	int r;
	(void)read;
	if(!rtc_same_device(object,rtc_device_get()))return ENODEV;
	r=rtc_read_alarm(&alarm);
	if(r==ENODATA||r==ERANGE){
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"enabled");ipcbus_write_bool(w,false);
		ipcbus_write_key(w,"pending");ipcbus_write_bool(w,false);
		ipcbus_write_key(w,"unix_sec");ipcbus_write_int(w,0);
		ipcbus_write_map_end(w);
		return w->error;
	}
	if(r)return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"enabled");ipcbus_write_bool(w,alarm.enabled);
	ipcbus_write_key(w,"pending");ipcbus_write_bool(w,alarm.pending);
	ipcbus_write_key(w,"unix_sec");
	ipcbus_write_int(w,MIN((int64_t)alarm.time.tv_sec,
		(int64_t)INT64_MAX));
	ipcbus_write_map_end(w);
	return w->error;
}

static int rtc_capabilities_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct rtc_object*object=priv;
	rtc_info info;
	int r;
	(void)read;
	if(!rtc_same_device(object,rtc_device_get()))return ENODEV;
	if((r=rtc_info_get(&info)))return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"set_time");ipcbus_write_bool(w,info.can_set_time);
	ipcbus_write_key(w,"set_alarm");ipcbus_write_bool(w,info.can_set_alarm);
	ipcbus_write_key(w,"acknowledge_alarm");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"granularity_sec");
	ipcbus_write_int(w,info.can_set_alarm?(int64_t)info.alarm_granularity_sec:0);
	ipcbus_write_key(w,"range_min_sec");
	ipcbus_write_int(w,info.can_set_alarm?info.alarm_range_min_sec:0);
	ipcbus_write_key(w,"range_max_sec");
	ipcbus_write_int(w,info.can_set_alarm?info.alarm_range_max_sec:0);
	ipcbus_write_key(w,"horizon_sec");
	ipcbus_write_int(w,info.can_set_alarm?(int64_t)info.alarm_horizon_sec:0);
	ipcbus_write_map_end(w);
	return w->error;
}

struct rtc_event{
	uint64_t sequence;
	uint64_t monotonic_ns;
	int64_t unix_sec;
	bool have_time;
	uint64_t generation;
	const char*field;
};

static void rtc_publish(struct rtc_object*object,const struct rtc_event*event){
	unsigned slot;
	ipcbus_kchannel*channel;
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!event)return;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	for(slot=0;slot<2;slot++){
		channel=slot?object->alarms:object->changed;
		if(!channel)continue;
		if(rtc_publish_test_hook)rtc_publish_test_hook(rtc_publish_test_priv);
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"sequence");
		ipcbus_write_int(&w,MIN(event->sequence,(uint64_t)INT64_MAX));
		ipcbus_write_key(&w,"monotonic_ns");
		ipcbus_write_int(&w,MIN(event->monotonic_ns,(uint64_t)INT64_MAX));
		ipcbus_write_key(&w,"field");ipcbus_write_string(&w,event->field);
		ipcbus_write_key(&w,"generation");
		ipcbus_write_int(&w,MIN(event->generation,(uint64_t)INT64_MAX));
		if(event->have_time){
			ipcbus_write_key(&w,"unix_sec");
			ipcbus_write_int(&w,event->unix_sec);
		}
		ipcbus_write_map_end(&w);
		if(!w.error&&!ipcbus_writer_finish(&w,&data,&length))
			(void)ipcbus_kchannel_send(channel,data,length);
		ipcbus_writer_fini(&w);
	}
}

static void rtc_alarm_work(work_struct*work){
	struct rtc_object*object=container_of(work,struct rtc_object,alarm_work);
	uintn_t ref_flags=spinlock_lock_irqsave(&object->ref_lock);
	wake_source*source=object->alarm_source;
	uint64_t ticket=object->alarm_event;
	object->alarm_event=0;
	spinlock_unlock_irqrestore(&object->ref_lock,ref_flags);
	struct rtc_event event;
	uintn_t alarm_flags;
	memzero(&event,sizeof(event));
	event.sequence=__atomic_add_fetch(&object->sequence,1,__ATOMIC_ACQ_REL);
	event.monotonic_ns=system_sample_ns();
	event.field="alarm";
	alarm_flags=spinlock_lock_irqsave(&object->alarm_event_lock);
	event.generation=object->alarm_event_generation;
	event.have_time=object->alarm_event_have_time;
	if(event.have_time)
		event.unix_sec=MIN(object->alarm_event_unix_sec,(int64_t)INT64_MAX);
	spinlock_unlock_irqrestore(&object->alarm_event_lock,alarm_flags);
	rtc_publish(object,&event);
	wake_source_finish_irq(source,ticket);
	rtc_object_put(object);
}

void rtc_ipcbus_test_flush_alarm(void){
	struct rtc_object*object=rtc_object_get();
	if(!object)return;
	flush_work(&object->alarm_work);
	rtc_object_put(object);
}

static void rtc_notify(struct rtc_object*object,const char*field){
	struct rtc_event event={
		.sequence=__atomic_add_fetch(&object->sequence,1,
			__ATOMIC_ACQ_REL),
		.monotonic_ns=system_sample_ns(),
		.field=field,
	};
	rtc_publish(object,&event);
}

void rtc_ipcbus_time_notify(device*dev){
	struct rtc_object*object=rtc_object_get();
	if(!object)return;
	if(!dev||rtc_same_device(object,dev))rtc_notify(object,"time");
	rtc_object_put(object);
}

void rtc_ipcbus_alarm_notify_wakeup(device*dev,uint64_t generation,
	const timespec*deadline,wake_source*source,uint64_t event){
	struct rtc_object*object=rtc_object_get();
	uintn_t alarm_flags;
	if(!object){wake_source_finish_irq(source,event);return;}
	if(!rtc_same_device(object,dev)){
		rtc_object_put(object);
		wake_source_finish_irq(source,event);
		return;
	}
	alarm_flags=spinlock_lock_irqsave(&object->alarm_event_lock);
	object->alarm_event_generation=generation;
	object->alarm_event_have_time=deadline!=NULL;
	if(deadline)object->alarm_event_unix_sec=deadline->tv_sec;
	spinlock_unlock_irqrestore(&object->alarm_event_lock,alarm_flags);
	uintn_t flags=spinlock_lock_irqsave(&object->ref_lock);
	bool available=!object->removed&&object->dev==dev&&rtc_event_wq;
	if(available&&event>object->alarm_event){
		object->alarm_source=source;
		object->alarm_event=event;
	}
	bool queued=available&&queue_work(rtc_event_wq,&object->alarm_work);
	spinlock_unlock_irqrestore(&object->ref_lock,flags);
	if(!available)wake_source_finish_irq(source,event);
	if(!queued)rtc_object_put(object);
}

void rtc_ipcbus_alarm_notify(device*dev,uint64_t generation,
	const timespec*deadline){
	struct rtc_object*object=rtc_object_get();
	uintn_t flags;
	if(!object)return;
	if(!rtc_same_device(object,dev)){rtc_object_put(object);return;}
	flags=spinlock_lock_irqsave(&object->alarm_event_lock);
	object->alarm_event_generation=generation;
	object->alarm_event_have_time=deadline!=NULL;
	if(deadline)object->alarm_event_unix_sec=deadline->tv_sec;
	spinlock_unlock_irqrestore(&object->alarm_event_lock,flags);
	if(rtc_event_wq&&!queue_work(rtc_event_wq,&object->alarm_work))
		rtc_object_put(object);
	else if(!rtc_event_wq)rtc_object_put(object);
}

static bool rtc_keys_only(ipcbus_view request,const char*const*keys,
	size_t count){
	size_t i,j;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return false;
	for(i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		bool found=false;
		if(!key)return false;
		for(j=0;j<count;j++)if(!strcmp(key,keys[j]))found=true;
		if(!found)return false;
	}
	return true;
}

static int rtc_check_instance(ipcbus_view request,struct rtc_object*object){
	int64_t instance;
	if(!ipcbus_view_int(ipcbus_view_get(request,"instance"),&instance))
		return -EINVAL;
	if(instance<=0||(uint64_t)instance!=object->instance)return -ESTALE;
	return 0;
}

static int rtc_reply_empty(ipcbus_kcall*call){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int rtc_set_time_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"instance","unix_sec","nsec"};
	struct rtc_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	timespec time;
	rtc_info info;
	int64_t sec,nsec=0;
	int r=0;
	if(!rtc_keys_only(request,keys,ARRAY_SIZE(keys)))return -EINVAL;
	if((r=rtc_check_instance(request,object)))return r;
	value=ipcbus_view_get(request,"unix_sec");
	if(!ipcbus_view_int(value,&sec))return -EINVAL;
	value=ipcbus_view_get(request,"nsec");
	if(value.at&&(!ipcbus_view_int(value,&nsec)||nsec<0||nsec>=1000000000L))
		return -EINVAL;
	time.tv_sec=(time_t)sec;
	time.tv_nsec=nsec;
	if((int64_t)time.tv_sec!=sec)return -ERANGE;
	if(!rtc_same_device(object,rtc_device_get()))return -ENODEV;
	if(!rtc_info_get(&info)&&!info.can_set_time)return -EOPNOTSUPP;
	r=rtc_set_time(&time);
	return r?-r:rtc_reply_empty(call);
}

static int rtc_set_alarm_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"instance","enabled","unix_sec","generation"};
	struct rtc_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	rtc_alarm alarm;
	rtc_info info;
	int64_t enabled,sec=0,generation=0;
	bool have_time;
	uint64_t applied=0;
	int r;
	if(!rtc_keys_only(request,keys,ARRAY_SIZE(keys)))return -EINVAL;
	if((r=rtc_check_instance(request,object)))return r;
	value=ipcbus_view_get(request,"enabled");
	if(!ipcbus_view_int(value,&enabled)||(enabled!=0&&enabled!=1))
		return -EINVAL;
	have_time=ipcbus_view_get(request,"unix_sec").at!=NULL;
	if(have_time){
		value=ipcbus_view_get(request,"unix_sec");
		if(!ipcbus_view_int(value,&sec))return -EINVAL;
	}
	value=ipcbus_view_get(request,"generation");
	if(value.at&&(!ipcbus_view_int(value,&generation)||generation<0))
		return -EINVAL;
	if(!rtc_same_device(object,rtc_device_get()))return -ENODEV;
	if(!rtc_info_get(&info)&&!info.can_set_alarm)return -EOPNOTSUPP;
	memzero(&alarm,sizeof(alarm));
	alarm.enabled=enabled!=0;
	alarm.time.tv_sec=(time_t)sec;
	if((int64_t)alarm.time.tv_sec!=sec)return -ERANGE;
	if(!alarm.enabled){
		if((r=rtc_alarm_enable(false)))return -r;
	}else{
		if(!have_time)return -EINVAL;
		if((r=rtc_set_alarm_tagged(&alarm,(uint64_t)generation,
			&applied)))return -r;
	}
	rtc_notify(object,"alarm");
	ipcbus_writer w;
	const void*data;
	size_t length;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");
	ipcbus_write_int(&w,MIN(applied,(uint64_t)INT64_MAX));
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

#ifdef CONFIG_SELFTEST
static int rtc_test_set_time_error_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"instance","error"};
	struct rtc_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t error;
	int r;
	if(!rtc_keys_only(request,keys,ARRAY_SIZE(keys)))return -EINVAL;
	if((r=rtc_check_instance(request,object)))return r;
	if(!ipcbus_view_int(ipcbus_view_get(request,"error"),&error)||
		error<=0||error>INT_MAX)return -EINVAL;
	if((r=rtc_test_inject_set_time_error((int)error)))return -r;
	return rtc_reply_empty(call);
}
#endif

static void rtc_methods_destroy(struct rtc_object*object){
#ifdef CONFIG_SELFTEST
	ipcbus_kmethod_destroy(object->test_set_time_error);
	object->test_set_time_error=NULL;
#endif
	ipcbus_kmethod_destroy(object->set_alarm);object->set_alarm=NULL;
	ipcbus_kmethod_destroy(object->set_time);object->set_time=NULL;
}

static void rtc_channels_destroy(struct rtc_object*object){
	ipcbus_kchannel_destroy(object->alarms);object->alarms=NULL;
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kproperty_destroy(object->capabilities);
	object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->alarm_prop);object->alarm_prop=NULL;
	ipcbus_kproperty_destroy(object->time_prop);object->time_prop=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
	ipcbus_kproperty_destroy(object->instance_prop);
	object->instance_prop=NULL;
	ipcbus_kproperty_destroy(object->device_prop);object->device_prop=NULL;
}

static void rtc_members_destroy(struct rtc_object*object){
	rtc_methods_destroy(object);
	rtc_channels_destroy(object);
}

static int rtc_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&rtc_ipcbus_lock);
	if(!rtc_root_ready){
		if(!rtc_event_wq)
			rtc_event_wq=alloc_ordered_workqueue("rtc-ipcbus",0);
		if(!rtc_event_wq)r=ENOMEM;
		if(!r)r=ipcbus_collection_init(&rtc_root,RTC_BUS_PATH);
		if(!r)rtc_root_ready=true;
	}
	mutex_unlock(&rtc_ipcbus_lock);
	return r;
}

void rtc_ipcbus_register(device*dev){
	struct rtc_object*object=NULL;
	uintn_t flags;
	int r=0;
	if(!dev)return;
	if((r=rtc_root_prepare()))goto fail;
	if(!(object=zalloc(sizeof(*object)))){r=ENOMEM;goto fail;}
	object->dev=dev;
	object->refs=1;
	object->instance=++rtc_serial;
	if(!object->instance)object->instance=++rtc_serial;
	object->generation=1;
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("rtc-ipcbus-refs");
	spinlock_init(&object->alarm_event_lock);
	INIT_WORK(&object->alarm_work,rtc_alarm_work);
	if(kobject_bus_path(object->path,sizeof(object->path),RTC_BUS_PATH,
	   dev->id)){r=ENAMETOOLONG;goto fail;}
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Device",
		IPCBUS_PROP_READONLY,0444,NULL,rtc_device_read,object,
		&object->device_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Instance",
		IPCBUS_PROP_READONLY,0444,NULL,rtc_instance_read,object,
		&object->instance_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,rtc_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Time",
		IPCBUS_PROP_READONLY,0444,NULL,rtc_time_read,object,
		&object->time_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Alarm",
		IPCBUS_PROP_READONLY,0444,NULL,rtc_alarm_read,object,
		&object->alarm_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Capabilities",
		IPCBUS_PROP_READONLY,0444,NULL,rtc_capabilities_read,object,
		&object->capabilities);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",0444,
		&object->changed);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"AlarmEvents",0400,
		&object->alarms);
	if(!r)r=ipcbus_kmethod_create_group(object->path,"SetTime",0,0,0700,rtc_set_time_call,object,&object->set_time);
	if(!r)r=ipcbus_kmethod_create_group(object->path,"SetAlarm",0,0,0700,rtc_set_alarm_call,object,&object->set_alarm);
#ifdef CONFIG_SELFTEST
	if(!r)r=ipcbus_kmethod_create_group(object->path,"TestSetTimeError",0,0,0600,
		rtc_test_set_time_error_call,object,&object->test_set_time_error);
#endif
	if(r)goto fail;
	if((r=ipcbus_collection_add(&rtc_root,object->path,
	   (uint32_t)MIN(object->instance,(uint64_t)UINT32_MAX))))goto fail;
	flags=spinlock_lock_irqsave(&rtc_publish_lock);
	__atomic_store_n(&rtc_object,object,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&rtc_publish_lock,flags);
	return;
fail:
	if(object){
		if(object->path[0])ipcbus_collection_remove(&rtc_root,object->path);
		rtc_members_destroy(object);
		free(object);
	}
	if(r)log_warn("rtc ipcbus: cannot publish %s: %s",dev->id,
		strerror(r));
}

void rtc_ipcbus_unregister(device*dev){
	struct rtc_object*object;
	uintn_t publish_flags,ref_flags;
	if(!dev)return;
	publish_flags=spinlock_lock_irqsave(&rtc_publish_lock);
	object=__atomic_exchange_n(&rtc_object,NULL,__ATOMIC_ACQ_REL);
	if(!object||object->dev!=dev){
		if(object)__atomic_store_n(&rtc_object,object,__ATOMIC_RELEASE);
		spinlock_unlock_irqrestore(&rtc_publish_lock,publish_flags);
		return;
	}
	ref_flags=spinlock_lock_irqsave(&object->ref_lock);
	object->removed=true;
	spinlock_unlock_irqrestore(&object->ref_lock,ref_flags);
	spinlock_unlock_irqrestore(&rtc_publish_lock,publish_flags);
	ipcbus_collection_remove(&rtc_root,object->path);
	rtc_methods_destroy(object);
	ref_flags=spinlock_lock_irqsave(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_irqsave_uninterruptible(
			&object->refs_wait,&object->ref_lock,&ref_flags);
	spinlock_unlock_irqrestore(&object->ref_lock,ref_flags);
	(void)cancel_work_sync(&object->alarm_work);
	rtc_channels_destroy(object);
	rtc_object_put(object);
}

REGISTER_IPCBUS_NAMESPACE(rtc,RTC_BUS_PATH,rtc_root_prepare);

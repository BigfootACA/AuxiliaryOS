/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "media"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/task/wait-event.h>
#include"core-internal.h"


static mutex media_lock=mutex_initiator("media-core");
static media_device*media_devices;
static ipcbus_kproperty*media_devices_prop,*media_version_prop;
static bool media_root_ready;
workqueue*media_release_wq;      /* made before any device; unregister flushes it */

/* The virtual codecs' registration, once: under virtual_lock. */
static enum{VIRTUAL_IDLE,VIRTUAL_STARTING,VIRTUAL_READY}virtual_state;
static spinlock virtual_lock=spinlock_initiator;
static wait_queue virtual_wait=wait_queue_initiator("media-virtual");
static task*virtual_owner;
static unsigned virtual_failures;
static int virtual_error;

#ifdef CONFIG_SELFTEST
/* Selftests: runs in the starting task before the registration; an errno fails it. */
int(*media_test_virtual_hook)(void);

void media_test_virtual_reset(void){
	uintn_t flags=spinlock_lock_irqsave(&virtual_lock);
	virtual_state=VIRTUAL_IDLE;
	spinlock_unlock_irqrestore(&virtual_lock,flags);
}
#endif

/*
 * Every caller returns with the devices there, or with the failure. Their own
 * registration comes back here through media_root_prepare().
 */
static int virtual_start(void){
	uintn_t flags=spinlock_lock_irqsave(&virtual_lock);
	unsigned seen=virtual_failures;
	int r=0;
	while(virtual_state==VIRTUAL_STARTING&&virtual_owner!=task_current()){
		r=wait_queue_wait_guarded_irqsave_killable(&virtual_wait,&virtual_lock,&flags);
		if(!r&&virtual_failures!=seen)r=virtual_error;
		if(r)break;
	}
	if(r||virtual_state!=VIRTUAL_IDLE){
		spinlock_unlock_irqrestore(&virtual_lock,flags);
		return r;
	}
	virtual_state=VIRTUAL_STARTING;
	virtual_owner=task_current();
	spinlock_unlock_irqrestore(&virtual_lock,flags);
#ifdef CONFIG_SELFTEST
	if(media_test_virtual_hook)r=media_test_virtual_hook();
#endif
	if(!r)r=mtcodec_media_init();
	flags=spinlock_lock_irqsave(&virtual_lock);
	virtual_state=r?VIRTUAL_IDLE:VIRTUAL_READY;
	virtual_owner=NULL;
	if(r){
		virtual_failures++;
		virtual_error=r;
	}
	spinlock_unlock_irqrestore(&virtual_lock,flags);
	wait_queue_wake_all(&virtual_wait);
	return r;
}

static int write_str_list(ipcbus_writer*w,const char*const*list){
	if(!list){ipcbus_write_null(w);return w->error;}
	ipcbus_write_array_begin(w);
	for(const char*const*at=list;*at;at++)ipcbus_write_string(w,*at);
	ipcbus_write_array_end(w);
	return w->error;
}

static int write_range(ipcbus_writer*w,const media_range*range){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"min");ipcbus_write_int(w,range->min);
	ipcbus_write_key(w,"max");ipcbus_write_int(w,range->max);
	ipcbus_write_key(w,"step");ipcbus_write_int(w,range->step);
	ipcbus_write_map_end(w);
	return w->error;
}

static int info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	const media_device*dev=priv;
	const media_device_info*info=dev->desc.info;
	(void)read;
	ipcbus_write_map_begin(w);
	if(info){
		ipcbus_write_key(w,"driver");
		ipcbus_write_string(w,info->driver?:"");
		ipcbus_write_key(w,"bus_info");
		ipcbus_write_string(w,info->bus_info?:"");
		ipcbus_write_key(w,"model");
		ipcbus_write_string(w,info->model?:"");
		ipcbus_write_key(w,"firmware");
		ipcbus_write_string(w,info->firmware?:"");
		ipcbus_write_key(w,"version");ipcbus_write_int(w,info->version);
		ipcbus_write_key(w,"flags");ipcbus_write_int(w,info->flags);
	}
	ipcbus_write_map_end(w);
	return w->error;
}

static int capabilities_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	const media_device*dev=priv;
	(void)read;
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<dev->desc.ncaps;i++){
		const media_caps*cap=&dev->desc.caps[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"codec");ipcbus_write_string(w,cap->codec);
		ipcbus_write_key(w,"direction");
		ipcbus_write_string(w,cap->direction);
		ipcbus_write_key(w,"model");ipcbus_write_string(w,cap->model);
		ipcbus_write_key(w,"profiles");
		write_str_list(w,cap->profiles);
		ipcbus_write_key(w,"coded");
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"formats");
		write_str_list(w,cap->coded_formats);
		ipcbus_write_key(w,"max_bitstream_size");
		ipcbus_write_int(w,cap->max_bitstream_size);
		ipcbus_write_map_end(w);
		ipcbus_write_key(w,"raw");
		ipcbus_write_array_begin(w);
		for(uint32_t j=0;j<cap->nraw;j++){
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"fourcc");
			ipcbus_write_string(w,cap->raw[j].fourcc);
			ipcbus_write_key(w,"modifiers");
			write_str_list(w,cap->raw[j].modifiers);
			ipcbus_write_map_end(w);
		}
		ipcbus_write_array_end(w);
		ipcbus_write_key(w,"width");write_range(w,&cap->width);
		ipcbus_write_key(w,"height");write_range(w,&cap->height);
		ipcbus_write_key(w,"max_mbps");ipcbus_write_int(w,cap->max_mbps);
		ipcbus_write_key(w,"max_sessions");
		ipcbus_write_int(w,cap->max_sessions);
		ipcbus_write_key(w,"frame_slots");write_range(w,&cap->frame_slots);
		ipcbus_write_key(w,"bitstream_slots");
		ipcbus_write_int(w,cap->bitstream_slots);
		ipcbus_write_key(w,"align");
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"width");ipcbus_write_int(w,cap->align.width);
		ipcbus_write_key(w,"height");ipcbus_write_int(w,cap->align.height);
		ipcbus_write_key(w,"plane");ipcbus_write_int(w,cap->align.plane);
		ipcbus_write_map_end(w);
		ipcbus_write_key(w,"features");
		write_str_list(w,cap->features);
		ipcbus_write_key(w,"stateless");
		if(cap->stateless_params){
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"decode_mode");
			write_str_list(w,cap->stateless_decode_modes);
			ipcbus_write_key(w,"start_code");
			write_str_list(w,cap->stateless_start_codes);
			ipcbus_write_key(w,"params");
			write_str_list(w,cap->stateless_params);
			ipcbus_write_map_end(w);
		}else ipcbus_write_null(w);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static int state_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	const media_device*dev=priv;
	(void)read;
	mutex_lock_uninterruptible((mutex*)&dev->lock);
	unsigned sessions=dev->nsessions;
	const char*power=dev->power?: "on";
	int error=dev->error;
	mutex_unlock((mutex*)&dev->lock);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"power");ipcbus_write_string(w,power);
	ipcbus_write_key(w,"sessions");ipcbus_write_int(w,sessions);
	ipcbus_write_key(w,"max_sessions");
	ipcbus_write_int(w,dev->desc.max_sessions);
	ipcbus_write_key(w,"load_mbps");ipcbus_write_int(w,0);
	ipcbus_write_key(w,"max_mbps");
	ipcbus_write_int(w,dev->desc.ncaps?dev->desc.caps[0].max_mbps:0);
	ipcbus_write_key(w,"error");ipcbus_write_int(w,error);
	ipcbus_write_map_end(w);
	return w->error;
}

static const media_caps*device_find_caps(const media_device*dev,
	const char*codec,const char*direction){
	for(size_t i=0;i<dev->desc.ncaps;i++)
		if(!strcmp(dev->desc.caps[i].codec,codec)&&
		   !strcmp(dev->desc.caps[i].direction,direction))
			return &dev->desc.caps[i];
	return NULL;
}

#ifdef CONFIG_SELFTEST
/* Runs in CreateSession once the session is published (stage 0), and once its ring is held (stage 1). */
void(*media_test_create_hook)(media_session*session,unsigned stage);
#endif

int media_device_create_session(media_device*dev,ipcbus_kcall*call){
	ipcbus_view request=ipcbus_kcall_request(call);
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	const char*codec=ipcbus_view_string(ipcbus_view_get(request,"codec"),NULL);
	const char*direction=ipcbus_view_string(ipcbus_view_get(request,
		"direction"),NULL);
	if(!codec||!direction)return -EINVAL;
	mutex_lock_uninterruptible(&dev->lock);
	bool open=!dev->removing;
	mutex_unlock(&dev->lock);
	if(!open)return -EPIPE;
	if(!device_find_caps(dev,codec,direction))return -EOPNOTSUPP;
	pid_t pid=0,tgid=0;
	ipcbus_kcall_sender(call,&pid,&tgid,NULL);
	uint64_t owner_bus=ipcbus_kcall_bus(call);
	struct mm_struct*owner_mm=ipcbus_kcall_mm(call);
	media_session*session=NULL;
	size_t config_len=ipcbus_view_size(request);
	int r=media_session_create(dev,codec,direction,request.at,config_len,
		owner_bus,pid,tgid,owner_mm,&session);
	if(r)return -r;
#ifdef CONFIG_SELFTEST
	if(media_test_create_hook)media_test_create_hook(session,0);
#endif
	/*
	 * Published: a Close or a removal may run from here on. Our reference keeps the session, and one of our own
	 * the ring, which a close drops the session's of.
	 */
	mutex_lock_uninterruptible(&session->lock);
	file*ring=session->closed?NULL:file_ref(session->ring);
	mutex_unlock(&session->lock);
	if(!ring){r=ECANCELED;goto fail;}
#ifdef CONFIG_SELFTEST
	if(media_test_create_hook)media_test_create_hook(session,1);
#endif
	if(owner_bus){
		ipcbus_kwatch*watch=NULL;
		bool closed;
		r=ipcbus_kcall_watch_bus(call,media_session_bus_gone,session,
			&watch);
		if(r)goto fail;
		/* A close takes the watch it finds under the lock: one that ran already leaves it to us. */
		mutex_lock_uninterruptible(&session->lock);
		if(!(closed=session->closed))session->bus_watch=watch;
		mutex_unlock(&session->lock);
		if(closed){
			ipcbus_kwatch_cancel(watch);
			r=ECANCELED;
			goto fail;
		}
	}
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,session->path);
	ipcbus_write_key(&w,"id");ipcbus_write_int(&w,(int64_t)session->id);
	ipcbus_write_key(&w,"ring");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"ring_size");
	ipcbus_write_int(&w,(int64_t)session->ring_size);
	ipcbus_write_key(&w,"sq_entries");
	ipcbus_write_int(&w,session->sq_entries);
	ipcbus_write_key(&w,"cq_entries");
	ipcbus_write_int(&w,session->cq_entries);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	/* A staged reply takes its own reference to the ring; a refused one takes none. */
	if(!r)r=ipcbus_kcall_reply_stage(call,data,len,&ring,1);
	ipcbus_writer_fini(&w);
	if(r)goto fail;
	ipcbus_kcall_reply_commit(call);
	file_unref(ring);
	media_session_put(session);
	return 0;
fail:
	/* Closed first: the session's reference to the ring goes by its close, ours after. */
	media_session_close(session);
	if(ring)file_unref(ring);
	media_session_put(session);
	return -r;
}

static int create_session_call(ipcbus_kcall*call,void*priv){
	return media_device_create_session(priv,call);
}

static int devices_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	mutex_lock_uninterruptible(&media_lock);
	ipcbus_write_array_begin(w);
	for(media_device*dev=media_devices;dev;dev=dev->next)
		ipcbus_write_string(w,dev->path);
	ipcbus_write_array_end(w);
	int r=w->error;
	mutex_unlock(&media_lock);
	return r;
}

static void devices_publish(void){
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	devices_read(&w,NULL,NULL);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_set(media_devices_prop,data,len);
	ipcbus_writer_fini(&w);
	if(r)log_warn("media: cannot publish device list: %s",strerror(r));
}

int media_root_prepare(void){
	static const int64_t version=AUX_MEDIA_ABI_VERSION;
	int r=0;
	mutex_lock_uninterruptible(&media_lock);
	if(!media_release_wq&&!(media_release_wq=alloc_workqueue("media-release",0,0))){
		mutex_unlock(&media_lock);
		return ENOMEM;
	}
	if(!media_root_ready){
		ipcbus_writer w;
		const void*data;
		size_t len;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_int(&w,version);
		r=ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_kproperty_create_mode("/kernel/media","Version",
			IPCBUS_PROP_READONLY,0444,data,len,NULL,NULL,
			&media_version_prop);
		ipcbus_writer_fini(&w);
		if(r)goto out;
		if(!r)r=ipcbus_kproperty_create_lazy("/kernel/media","Devices",
			IPCBUS_PROP_READONLY,0444,NULL,devices_read,NULL,
			&media_devices_prop);
		if(!r)media_root_ready=true;
		else{
			/* Left published, its name would fail every later attempt. */
			ipcbus_kproperty_destroy(media_version_prop);
			media_version_prop=NULL;
		}
	}
out:
	mutex_unlock(&media_lock);
	return r?r:virtual_start();
}

REGISTER_IPCBUS_NAMESPACE(media,"/kernel/media",media_root_prepare);

static bool media_name_valid(const char*name){
	size_t n=name?strlen(name):0;
	if(!n||n>32)return false;
	for(const unsigned char*p=(const unsigned char*)name;*p;p++)
		if(!((*p>='a'&&*p<='z')||(*p>='0'&&*p<='9')||*p=='-'))return false;
	return true;
}

/* Each destroy waits for the calls and reads that are in its handler. */
static void device_objects_destroy(media_device*dev){
	ipcbus_kchannel*events;
	ipcbus_kmethod_destroy(dev->create_m),dev->create_m=NULL;
	ipcbus_kproperty_destroy(dev->state_prop),dev->state_prop=NULL;
	ipcbus_kproperty_destroy(dev->caps_prop),dev->caps_prop=NULL;
	ipcbus_kproperty_destroy(dev->info_prop),dev->info_prop=NULL;
	mutex_lock_uninterruptible(&dev->lock);
	events=dev->events;
	dev->events=NULL;
	mutex_unlock(&dev->lock);
	ipcbus_kchannel_destroy(events);
}

static void device_release(media_device*dev){
	device_objects_destroy(dev);
	free(dev);
}

void media_device_get(media_device*dev){
	if(!dev)return;
	mutex_lock_uninterruptible(&dev->lock);
	if(dev->refs)dev->refs++;
	mutex_unlock(&dev->lock);
}

void media_device_put(media_device*dev){
	bool release=false;
	if(!dev)return;
	mutex_lock_uninterruptible(&dev->lock);
	if(dev->refs&&!--dev->refs)release=true;
	mutex_unlock(&dev->lock);
	if(release)device_release(dev);
}

static bool media_device_capture_only(const media_device_desc*desc){
	if(!desc||!desc->caps||!desc->ncaps)return false;
	for(size_t i=0;i<desc->ncaps;i++)
		if(!desc->caps[i].direction||strcmp(desc->caps[i].direction,"capture"))
			return false;
	return true;
}

int media_device_register(const media_device_desc*desc,
	media_device**out){
	if(!out)return EINVAL;
	*out=NULL;
	if(!desc||!desc->name||!media_name_valid(desc->name)||
	   !desc->caps||!desc->ncaps)return EINVAL;
	int r=media_root_prepare();
	if(r)return r;
	media_device*dev=zalloc(sizeof(*dev));
	if(!dev)return ENOMEM;
	*dev=(media_device){.desc=*desc,.power="on",.refs=1};
	snprintf(dev->path,sizeof(dev->path),"/kernel/media/%s",desc->name);
	mutex_init(&dev->lock,dev->path);
	dev->sessions_wait=(wait_queue)wait_queue_initiator("media-device");
	r=ipcbus_kproperty_create_lazy(dev->path,"Info",IPCBUS_PROP_READONLY,
		0444,NULL,info_read,dev,&dev->info_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(dev->path,"Capabilities",
		IPCBUS_PROP_READONLY,0444,NULL,capabilities_read,dev,
		&dev->caps_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(dev->path,"State",
		IPCBUS_PROP_READONLY,0444,NULL,state_read,dev,&dev->state_prop);
	if(!r)r=ipcbus_kchannel_create_mode(dev->path,"Events",0444,
		&dev->events);
	uint32_t create_mode=desc->create_mode?:
		(media_device_capture_only(desc)?0600:0777);
	if(!r)r=ipcbus_kmethod_create_group(dev->path,"CreateSession",0,
		desc->create_gid,create_mode,create_session_call,dev,&dev->create_m);
	if(r){media_device_put(dev);return r;}
	mutex_lock_uninterruptible(&media_lock);
	dev->next=media_devices;
	media_devices=dev;
	mutex_unlock(&media_lock);
	devices_publish();
	*out=dev;
	return 0;
}

void media_device_unregister(media_device*dev){
	if(!dev)return;
	mutex_lock_uninterruptible(&media_lock);
	for(media_device**at=&media_devices;*at;at=&(*at)->next)
		if(*at==dev){*at=dev->next;break;}
	mutex_unlock(&media_lock);
	devices_publish();
	mutex_lock_uninterruptible(&dev->lock);
	dev->removing=true;
	mutex_unlock(&dev->lock);
	/* They read what the driver frees, and hold the name it may register again. */
	device_objects_destroy(dev);
	for(;;){
		media_session*session=NULL;
		mutex_lock_uninterruptible(&dev->lock);
		for(media_session*at=dev->sessions;at;at=at->next)
			if(!__atomic_load_n(&at->closed,__ATOMIC_ACQUIRE)&&
			   media_session_get_unless_zero(at)){
				session=at;
				break;
			}
		mutex_unlock(&dev->lock);
		if(!session)break;
		media_session_close(session);
		media_session_put(session);
	}
	/* One that somebody else closes counts until the driver has let it go. */
	(void)wait_event_uninterruptible(&dev->sessions_wait,
		!__atomic_load_n(&dev->nsessions,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&dev->closing,__ATOMIC_ACQUIRE));
	/* The releases those Close calls left to a worker. */
	flush_workqueue(media_release_wq);
	media_device_put(dev);
}

media_device*media_device_find(const char*name){
	if(!name)return NULL;
	media_device*found=NULL;
	mutex_lock_uninterruptible(&media_lock);
	for(media_device*dev=media_devices;dev;dev=dev->next)
		if(!strcmp(dev->desc.name,name)){found=dev;break;}
	mutex_unlock(&media_lock);
	return found;
}

void*media_device_priv(media_device*dev){
	return dev?dev->desc.priv:NULL;
}

/* One device event on its Events channel (media design §6.1): {type, error}. */
static void device_event_publish(media_device*dev,const char*type,int error){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!dev->events)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,type);
	if(error)ipcbus_write_key(&w,"error"),ipcbus_write_int(&w,-error);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kchannel_send(dev->events,data,len);
	ipcbus_writer_fini(&w);
	if(r)log_warn("media: cannot publish a device event: %s",strerror(r));
}
void media_device_fail(media_device*dev,int error){
	if(!dev)return;
	mutex_lock_uninterruptible(&dev->lock);
	dev->power="failed";
	dev->error=-error;
	mutex_unlock(&dev->lock);
}

/* Events go out under dev->lock with the State they describe, so they keep its order. */
void media_device_recovering(media_device*dev,int error){
	if(!dev)return;
	if(error<=0){
		/* The event must carry an errno: an unknown one is EIO. */
		log_warn("media: %s: firmware crash without an errno (%d), reported as EIO",dev->path,error);
		error=EIO;
	}
	mutex_lock_uninterruptible(&dev->lock);
	dev->power="recovering";
	dev->error=-error;
	device_event_publish(dev,"FirmwareCrashed",error);
	mutex_unlock(&dev->lock);
}

void media_device_recover(media_device*dev){
	bool was_on;
	if(!dev)return;
	mutex_lock_uninterruptible(&dev->lock);
	was_on=!dev->power||!strcmp(dev->power,"on");
	dev->power="on";
	dev->error=0;
	if(!was_on)device_event_publish(dev,"Recovered",0);
	mutex_unlock(&dev->lock);
}

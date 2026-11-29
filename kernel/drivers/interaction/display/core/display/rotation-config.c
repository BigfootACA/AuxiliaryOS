/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The system setting /display/rotation/<output device> replaces the rotation
 * an output's description asks for. Each output gets a watcher task that
 * applies the setting while confd runs and drops it when it is deleted.
 */
#include"display-core.h"
#include<kernel/ipc/kconf.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task-api.h>

#define DISPLAY_ROTATION_CONFIG "/display/rotation/"
/* Up to five seconds of short retries while an output is mid-composition. */
#define DISPLAY_ROTATION_RETRY_MS 20
#define DISPLAY_ROTATION_RETRY_LIMIT 250

typedef struct display_rotation_watch display_rotation_watch;
struct display_rotation_watch{
	device*dev;
	task*worker;
	kconf_watch_t*config;
	display_rotation_watch*next;
	/* The setting last read, applied or still waiting for a busy output. */
	uint32_t degrees;
	bool enabled;
	/* enabled and degrees hold a value read from the configuration. */
	bool known;
	bool pending;
	bool stop;
	char path[sizeof(DISPLAY_ROTATION_CONFIG)+64];
};

static mutex display_rotation_lock=mutex_initiator("display-rotation");
static display_rotation_watch*display_rotation_watches;

int display_rotation_config_set(device*dev,bool enabled,uint32_t degrees,const bool*stop){
	/* A busy output refuses a turn mid-composition and keeps its old one: try again. */
	for(unsigned attempt=0;;attempt++){
		int r=display_set_rotation_override(dev,enabled,degrees);
		if(r!=EBUSY||attempt>=DISPLAY_ROTATION_RETRY_LIMIT||
			(stop&&__atomic_load_n(stop,__ATOMIC_ACQUIRE)))return r;
		(void)task_msleep_interruptible(DISPLAY_ROTATION_RETRY_MS);
	}
}

static void display_rotation_config_try(display_rotation_watch*watch){
	int r;
	if(!watch->pending)return;
	r=display_rotation_config_set(watch->dev,watch->enabled,watch->degrees,&watch->stop);
	if(r==EBUSY)return;
	watch->pending=false;
	if(r)dev_warn(watch->dev,"rotation setting %s: %s",watch->path,strerror(r));
}

static void display_rotation_config_apply(display_rotation_watch*watch,int result,const void*buf,size_t len){
	int64_t value;
	bool enabled;
	uint32_t degrees;
	if(result==ENOENT)enabled=false,degrees=0;
	else if(result)return;
	else if(!ipcbus_view_int(ipcbus_view_root(buf,len,NULL),&value)||
		(value!=0&&value!=90&&value!=180&&value!=270)){
		dev_warn(watch->dev,"ignoring rotation setting %s: not 0, 90, 180 or 270",watch->path);
		return;
	}else enabled=true,degrees=(uint32_t)value;
	if(!watch->known||watch->enabled!=enabled||watch->degrees!=degrees){
		if(enabled)dev_info(watch->dev,"rotation setting %s: %"FMT_U32" degrees",watch->path,degrees);
		else if(watch->known)dev_info(watch->dev,"rotation setting %s: cleared",watch->path);
		watch->enabled=enabled,watch->degrees=degrees,watch->known=true;
		/* Kept while an output is busy; retries only run for this changed value. */
		watch->pending=true;
	}
	display_rotation_config_try(watch);
}

static int display_rotation_worker(void*arg){
	display_rotation_watch*watch=arg;
	kconf_watch_t*config=NULL;
	uint64_t buf[16];
	size_t len=0;
	bool watched=false;
	int r;
	while(!__atomic_load_n(&watch->stop,__ATOMIC_ACQUIRE)){
		if(!config){
			if(kconf_watch_begin(watch->path,&config)){
				config=NULL;
				(void)task_msleep_interruptible(1000);
				continue;
			}
			mutex_lock_uninterruptible(&display_rotation_lock);
			watch->config=config;
			bool stop=__atomic_load_n(&watch->stop,__ATOMIC_ACQUIRE);
			if(stop)kconf_watch_cancel(config);
			mutex_unlock(&display_rotation_lock);
			if(stop)break;
			if(!watched)dev_info(watch->dev,"rotation setting %s: watching",watch->path);
			watched=true;
		}
		r=kconf_wait(config,buf,sizeof(buf),&len,-1);
		if(__atomic_load_n(&watch->stop,__ATOMIC_ACQUIRE))break;
		if(r==EOVERFLOW||r==ECONNRESET||r==ERANGE||r==EPROTO||r==ETIMEDOUT||r==EPIPE){
			/* Resubscribe after lost events, a service restart, or an incomplete Get. */
			mutex_lock_uninterruptible(&display_rotation_lock);
			if(watch->config==config)watch->config=NULL;
			mutex_unlock(&display_rotation_lock);
			kconf_unwatch(config);
			config=NULL;
			continue;
		}
		display_rotation_config_apply(watch,r,buf,len);
	}
	if(config){
		mutex_lock_uninterruptible(&display_rotation_lock);
		if(watch->config==config)watch->config=NULL;
		mutex_unlock(&display_rotation_lock);
		kconf_unwatch(config);
	}
	return 0;
}

static int display_rotation_added(device*dev){
	display_rotation_watch*watch;
	if(unlikely(!dev||!dev->id[0]))RET(0);
	if(unlikely(!(watch=zalloc(sizeof(*watch)))))RET(ENOMEM);
	watch->dev=dev;
	snprintf(watch->path,sizeof(watch->path),DISPLAY_ROTATION_CONFIG "%s",dev->id);
	for(char*c=watch->path+sizeof(DISPLAY_ROTATION_CONFIG)-1;*c;c++)if(*c=='/')*c='-';
	watch->worker=task_create_kernel_ex(
		"display-rotation",display_rotation_worker,watch,TASK_PRIORITY_DEFAULT,false
	);
	if(!watch->worker||task_start(watch->worker)!=0){
		if(watch->worker)task_free(watch->worker);
		free(watch);
		/* The described rotation still applies; only the setting is unavailable. */
		dev_warn(dev,"no rotation setting watcher");
		RET(0);
	}
	mutex_lock_uninterruptible(&display_rotation_lock);
	watch->next=display_rotation_watches,display_rotation_watches=watch;
	mutex_unlock(&display_rotation_lock);
	RET(0);
}

static int display_rotation_removed(device*dev){
	display_rotation_watch*watch=NULL;
	mutex_lock_uninterruptible(&display_rotation_lock);
	for(display_rotation_watch**at=&display_rotation_watches;*at;at=&(*at)->next)
		if((*at)->dev==dev){
			watch=*at,*at=watch->next;
			break;
		}
	if(watch){
		__atomic_store_n(&watch->stop,true,__ATOMIC_RELEASE);
		if(watch->config)kconf_watch_cancel(watch->config);
	}
	mutex_unlock(&display_rotation_lock);
	if(!watch)RET(0);
	(void)task_join(watch->worker,NULL);
	free(watch);
	RET(0);
}

static display_client display_rotation_client={
	.added=display_rotation_added,
	.removed=display_rotation_removed,
};

static void display_rotation_config_init(void){
	int r=display_client_register(&display_rotation_client);
	if(r)log_warn("display rotation settings: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(display_rotation_config_init);

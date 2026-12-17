// SPDX-License-Identifier: LGPL-3.0-or-later

#include<errno.h>
#include<string.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ns/capable.h>
#include<kernel/task/sync.h>
#include"suspend-private.h"

#define SUSPEND_PATH "/kernel/power/suspend"
#define BUS_LEASE_LIMIT 8U

struct lease_binding{
	uint64_t bus;
	uid_t uid;
	wake_lease_id id;
	ipcbus_kwatch*watch;
};

static mutex binding_lock=mutex_initiator("suspend-bindings");
static struct lease_binding bindings[WAKE_LEASE_LIMIT];
static struct{
	uint64_t bus;
	bool gone;
	ipcbus_kwatch*watch;
}control;
static ipcbus_kproperty*status_prop;
static ipcbus_kchannel*transitions;

static void lease_gone(uint64_t bus,void*priv){
	struct lease_binding*b=priv;
	(void)wake_lease_release(bus,b->id);
}

static void control_gone(uint64_t bus,void*priv){
	(void)priv;
	suspend_disconnect(bus,&control.gone);
}

static void binding_clear(struct lease_binding*b){
	ipcbus_kwatch_cancel(b->watch);
	*b=(struct lease_binding){0};
}

static void control_clear(void){
	ipcbus_kwatch_cancel(control.watch);
	control.watch=NULL;
	control.bus=0;
	control.gone=false;
}

static void reap_locked(void){
	for(size_t i=0;i<ARRAY_SIZE(bindings);i++){
		struct lease_binding*b=&bindings[i];
		if(b->bus&&!wake_lease_exists(b->bus,b->id))binding_clear(b);
	}
	uintn_t flags=spinlock_lock_irqsave(&wake_lock);
	bool gone=control.gone;
	spinlock_unlock_irqrestore(&wake_lock,flags);
	if(gone)control_clear();
}

void suspend_bus_reap(void){
	mutex_lock_uninterruptible(&binding_lock);
	reap_locked();
	mutex_unlock(&binding_lock);
}

static int authenticated(ipcbus_kcall*call,ipcbus_kread*who){
	ipcbus_kcall_read(call,who);
	if(who->kernel||!who->bus||!who->ptrace.valid||!ipcbus_kcall_mm(call))return EPERM;
	if(ipcbus_kcall_nfiles(call))return EINVAL;
	return 0;
}

static int stage(ipcbus_kcall*call,wake_lease_id id){
	uint64_t buf[8];
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	if(id){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"id");ipcbus_write_int(&w,id);
		ipcbus_write_map_end(&w);
	}else ipcbus_write_null(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply_stage(call,data,len,NULL,0);
	ipcbus_writer_fini(&w);
	return r;
}

static int acquire(ipcbus_kcall*call,void*priv){
	(void)priv;
	ipcbus_kread who;
	int r=authenticated(call,&who);
	if(r)return -r;
	if(!(who.ptrace.effective&(1ULL<<NS_CAP_BLOCK_SUSPEND)))return -EPERM;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t timeout;
	size_t len;
	const char*tag=ipcbus_view_string(ipcbus_view_get(request,"tag"),&len);
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||ipcbus_view_count(request)!=2||
		!tag||!ipcbus_view_int(ipcbus_view_get(request,"timeout_ms"),&timeout))return -EINVAL;
	if(len>WAKE_TAG_MAX)return -EMSGSIZE;
	if(!len||memchr(tag,0,len))return -EINVAL;
	char name[WAKE_TAG_MAX+1];
	memcpy(name,tag,len);
	name[len]=0;

	mutex_lock_uninterruptible(&binding_lock);
	reap_locked();
	struct lease_binding*slot=NULL;
	unsigned same_bus=0,same_uid=0;
	for(size_t i=0;i<ARRAY_SIZE(bindings);i++){
		struct lease_binding*b=&bindings[i];
		if(!b->bus){if(!slot)slot=b;continue;}
		if(b->bus==who.bus)same_bus++;
		if(b->uid==who.uid)same_uid++;
	}
	if(same_bus>=BUS_LEASE_LIMIT||same_uid>=WAKE_OWNER_LEASE_LIMIT)r=EDQUOT;
	else if(!slot)r=ENOSPC;
	else if(!(r=wake_lease_reserve(who.bus,name,timeout,&slot->id))){
		slot->bus=who.bus;
		slot->uid=who.uid;
		r=ipcbus_kcall_watch_bus(call,lease_gone,slot,&slot->watch);
		if(!r)r=stage(call,slot->id);
		if(!r){
			r=wake_lease_activate(who.bus,slot->id);
			if(r==ENOENT)r=ECONNRESET;
		}
		if(r){
			(void)wake_lease_release(who.bus,slot->id);
			binding_clear(slot);
		}else ipcbus_kcall_reply_commit(call);
	}
	mutex_unlock(&binding_lock);
	return -r;
}

static int release(ipcbus_kcall*call,void*priv){
	(void)priv;
	ipcbus_kread who;
	int r=authenticated(call,&who);
	if(r)return -r;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t id;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||ipcbus_view_count(request)!=1||
		!ipcbus_view_int(ipcbus_view_get(request,"id"),&id)||id<=0)return -EINVAL;
	if((r=stage(call,0)))return -r;
	mutex_lock_uninterruptible(&binding_lock);
	r=ENOENT;
	for(size_t i=0;i<ARRAY_SIZE(bindings);i++){
		struct lease_binding*b=&bindings[i];
		if(b->id!=(uint64_t)id||b->bus!=who.bus||b->uid!=who.uid)continue;
		r=wake_lease_release(b->bus,b->id);
		binding_clear(b);
		break;
	}
	if(!r)ipcbus_kcall_reply_commit(call);
	mutex_unlock(&binding_lock);
	return -r;
}

static int policy(ipcbus_kcall*call,void*priv){
	ipcbus_kread who;
	int r=authenticated(call,&who);
	if(r)return -r;
	if(who.ptrace.uid||who.ptrace.euid||!(who.ptrace.effective&(1ULL<<NS_CAP_SYS_ADMIN)))return -EPERM;
	if(ipcbus_view_type(ipcbus_kcall_request(call))!=IPCBUS_TYPE_NULL)return -EINVAL;
	if((r=stage(call,0)))return -r;
	mutex_lock_uninterruptible(&binding_lock);
	reap_locked();
	if(!priv){
		suspend_stop(0);
		control_clear();
	}else if(control.bus){
		r=control.bus==who.bus?suspend_start(who.bus,&control.gone):EBUSY;
	}else{
		r=ipcbus_kcall_watch_bus(call,control_gone,NULL,&control.watch);
		if(!r){
			control.bus=who.bus;
			r=suspend_start(who.bus,&control.gone);
			if(r)control_clear();
		}
	}
	if(!r)ipcbus_kcall_reply_commit(call);
	mutex_unlock(&binding_lock);
	return -r;
}

static const char*reason_name(enum suspend_reason reason){
	switch(reason){
		case SUSPEND_RTC:return "rtc";
		case SUSPEND_HELD:return "held";
		case SUSPEND_DISABLED:return "disabled";
		case SUSPEND_CONFLICT:return "conflict";
		case SUSPEND_SOURCE_LOST:return "source_lost";
		case SUSPEND_FREEZE_TIMEOUT:return "freeze_timeout";
		case SUSPEND_SAFETY_TIMEOUT:return "safety_timeout";
		case SUSPEND_ERROR:return "error";
		case SUSPEND_DEVICE:return "device";
		default:return "none";
	}
}

static const char*phase_name(enum suspend_phase phase){
	switch(phase){
		case SUSPEND_PREPARING:return "preparing";
		case SUSPEND_IDLE:return "idle";
		case SUSPEND_RESUMING:return "resuming";
		default:return "awake";
	}
}

static void write_status(ipcbus_writer*w,const suspend_status*s){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"seq");ipcbus_write_int(w,s->seq);
	ipcbus_write_key(w,"active");ipcbus_write_int(w,s->active);
	ipcbus_write_key(w,"cycle");ipcbus_write_int(w,s->cycle);
	ipcbus_write_key(w,"entries");ipcbus_write_int(w,s->entries);
	ipcbus_write_key(w,"resumes");ipcbus_write_int(w,s->resumes);
	ipcbus_write_key(w,"aborts");ipcbus_write_int(w,s->aborts);
	ipcbus_write_key(w,"rtc_events");ipcbus_write_int(w,s->rtc_events);
	ipcbus_write_key(w,"idle_ms");ipcbus_write_int(w,s->idle_ms);
	ipcbus_write_key(w,"supported");ipcbus_write_bool(w,s->supported);
	ipcbus_write_key(w,"autosleep");ipcbus_write_bool(w,s->autosleep);
	ipcbus_write_key(w,"phase");ipcbus_write_string(w,phase_name(s->phase));
	ipcbus_write_key(w,"last_reason");ipcbus_write_string(w,reason_name(s->reason));
	ipcbus_write_key(w,"last_errno");ipcbus_write_int(w,s->error);
	ipcbus_write_key(w,"last_device");ipcbus_write_string(w,s->last_device);
	ipcbus_write_key(w,"device_resume_errors");ipcbus_write_int(w,s->device_resume_errors);
	ipcbus_write_key(w,"device_skipped");ipcbus_write_int(w,s->device_skipped);
	ipcbus_write_map_end(w);
}

static int read_status(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	suspend_status s;
	suspend_get_status(&s);
	write_status(w,&s);
	return w->error;
}

void suspend_bus_publish(const suspend_status*s,bool completed){
	uint64_t buf[128];
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,buf,sizeof(buf));
	if(completed){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"seq");ipcbus_write_int(&w,s->seq);
		ipcbus_write_key(&w,"cycle");ipcbus_write_int(&w,s->cycle);
		ipcbus_write_key(&w,"result");ipcbus_write_string(&w,s->entered?"resumed":"aborted");
		ipcbus_write_key(&w,"reason");ipcbus_write_string(&w,reason_name(s->reason));
		ipcbus_write_key(&w,"errno");ipcbus_write_int(&w,s->error);
		ipcbus_write_key(&w,"device");ipcbus_write_string(&w,s->last_device);
		ipcbus_write_map_end(&w);
		if(!ipcbus_writer_finish(&w,&data,&len))ipcbus_kchannel_send(transitions,data,len);
	}else{
		write_status(&w,s);
		if(!ipcbus_writer_finish(&w,&data,&len))ipcbus_kproperty_set(status_prop,data,len);
	}
	ipcbus_writer_fini(&w);
}

int suspend_bus_init(void){
	static ipcbus_kmethod*get_lease,*put_lease,*start,*stop;
	int r=ipcbus_kproperty_create_lazy(SUSPEND_PATH,"Status",IPCBUS_PROP_READONLY,0444,NULL,read_status,NULL,&status_prop);
	if(!r)r=ipcbus_kchannel_create_mode(SUSPEND_PATH,"Transitions",0444,&transitions);
	if(!r)r=ipcbus_kmethod_create_group(SUSPEND_PATH,"Acquire",0,0,0111,acquire,NULL,&get_lease);
	if(!r)r=ipcbus_kmethod_create_group(SUSPEND_PATH,"Release",0,0,0111,release,NULL,&put_lease);
	if(!r)r=ipcbus_kmethod_create_group(SUSPEND_PATH,"StartAutosleep",0,0,0100,policy,&start,&start);
	if(!r)r=ipcbus_kmethod_create_group(SUSPEND_PATH,"StopAutosleep",0,0,0100,policy,NULL,&stop);
	if(r){
		ipcbus_kmethod_destroy(start);
		ipcbus_kmethod_destroy(put_lease);
		ipcbus_kmethod_destroy(get_lease);
		ipcbus_kchannel_destroy(transitions);
		ipcbus_kproperty_destroy(status_prop);
	}
	return r;
}

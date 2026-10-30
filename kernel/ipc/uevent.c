/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ipc/uevent.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>

#define EVENT_SLOTS 512
#define EVENT_PAGE_MAX 64
#define EVENT_PAGE_BYTES 65536U

typedef struct kernel_event{
	uint64_t seq,instance,monotonic_ns;
	char action[8],path[256],subsystem[32],id[128],driver[64],env[512];
	size_t envlen;
}kernel_event;

static kernel_event journal[EVENT_SLOTS],delivery[EVENT_SLOTS];
static unsigned journal_head,journal_count,delivery_head,delivery_count;
static uint64_t sequence,dropped;
static spinlock event_lock=spinlock_initiator;
static ipcbus_kchannel*channel;
static bool delivery_started;
static void publish_events(work_struct*work);
static DECLARE_DELAYED_WORK(event_work,publish_events);

bool kernel_uevent_listening(void){
	return ipcbus_kchannel_listening(__atomic_load_n(&channel,__ATOMIC_ACQUIRE));
}

uint64_t kernel_uevent_sequence(void){
	uintn_t flags=spinlock_lock_irqsave(&event_lock);
	uint64_t seq=sequence;
	spinlock_unlock_irqrestore(&event_lock,flags);
	return seq;
}

static uint64_t monotonic_ns(void){
	uint64_t freq=timer_read_freq(),tick=timer_read_tick();
	if(!freq)return 0;
	return tick/freq*1000000000ULL+tick%freq*1000000000ULL/freq;
}

static int write_event(ipcbus_writer*w,const kernel_event*event){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ACTION");ipcbus_write_string(w,event->action);
	ipcbus_write_key(w,"DEVPATH");ipcbus_write_string(w,event->path);
	ipcbus_write_key(w,"SUBSYSTEM");ipcbus_write_string(w,event->subsystem);
	ipcbus_write_key(w,"DEVICE");ipcbus_write_string(w,event->id);
	ipcbus_write_key(w,"DRIVER");ipcbus_write_string(w,event->driver);
	ipcbus_write_key(w,"SEQNUM");ipcbus_write_int(w,event->seq);
	ipcbus_write_key(w,"INSTANCE");ipcbus_write_int(w,event->instance);
	ipcbus_write_key(w,"MONOTONIC_NS");ipcbus_write_int(w,event->monotonic_ns);
	ipcbus_write_key(w,"ENV");ipcbus_write_array_begin(w);
	for(size_t at=0;at<event->envlen;at+=strlen(event->env+at)+1)
		ipcbus_write_string(w,event->env+at);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

int kernel_uevent(const char*action,const char*path,const char*subsystem,
	const char*id,const char*driver,uint64_t instance,
	const char*const*env,size_t nenv){
	static const char*const actions[]={"add","remove","change","bind","unbind","online","offline","move"};
	bool valid=false;
	for(unsigned i=0;i<ARRAY_SIZE(actions);i++)if(!strcmp(action,actions[i]))valid=true;
	if(!valid)return EINVAL;
	kernel_event event={.instance=instance,.monotonic_ns=monotonic_ns()};
	if(strlcpy(event.action,action,sizeof(event.action))>=sizeof(event.action)||
		strlcpy(event.path,path,sizeof(event.path))>=sizeof(event.path)||
		strlcpy(event.subsystem,subsystem,sizeof(event.subsystem))>=sizeof(event.subsystem)||
		strlcpy(event.id,id,sizeof(event.id))>=sizeof(event.id)||
		strlcpy(event.driver,driver?:"",sizeof(event.driver))>=sizeof(event.driver))return EMSGSIZE;
	for(size_t i=0;i<nenv;i++){
		size_t len=strlen(env[i])+1;
		if(len>sizeof(event.env)-event.envlen)return EMSGSIZE;
		memcpy(event.env+event.envlen,env[i],len);
		event.envlen+=len;
	}
	bool live=delivery_started&&kernel_uevent_listening();
	uintn_t flags=spinlock_lock_irqsave(&event_lock);
	event.seq=++sequence;
	if(journal_count==EVENT_SLOTS){
		journal_head=(journal_head+1)%EVENT_SLOTS;
		journal_count--;
		dropped++;
	}
	journal[(journal_head+journal_count++)%EVENT_SLOTS]=event;
	if(live){
		if(delivery_count==EVENT_SLOTS){
			delivery_head=(delivery_head+1)%EVENT_SLOTS;
			delivery_count--;
			dropped++;
		}
		delivery[(delivery_head+delivery_count++)%EVENT_SLOTS]=event;
	}
	spinlock_unlock_irqrestore(&event_lock,flags);
	if(live)queue_delayed_work(system_wq,&event_work,1);
	return 0;
}

static void publish_events(work_struct*work){
	(void)work;
	for(;;){
		kernel_event event;
		uintn_t flags=spinlock_lock_irqsave(&event_lock);
		if(!delivery_count){spinlock_unlock_irqrestore(&event_lock,flags);break;}
		event=delivery[delivery_head];delivery_head=(delivery_head+1)%EVENT_SLOTS;delivery_count--;
		spinlock_unlock_irqrestore(&event_lock,flags);
		ipcbus_writer w;
		const void*data;
		size_t len;
		ipcbus_writer_init(&w,NULL,0);
		write_event(&w,&event);
		int r=ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_kchannel_send(channel,data,len);
		ipcbus_writer_fini(&w);
		if(r){
			flags=spinlock_lock_irqsave(&event_lock);
			dropped++;
			spinlock_unlock_irqrestore(&event_lock,flags);
		}
	}
}

void kernel_uevent_flush(void){
	if(channel&&delivery_started)queue_delayed_work(system_wq,&event_work,0);
	if(channel)flush_delayed_work(&event_work);
}

enum{EVENT_PROP_SEQUENCE,EVENT_PROP_OLDEST,EVENT_PROP_DROPPED};

static int read_event_property(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	(void)read;
	uintptr_t which=(uintptr_t)priv;
	uintn_t flags=spinlock_lock_irqsave(&event_lock);
	uint64_t value=which==EVENT_PROP_SEQUENCE?sequence:
		which==EVENT_PROP_OLDEST?(journal_count?journal[journal_head].seq:sequence+1):dropped;
	spinlock_unlock_irqrestore(&event_lock,flags);
	return ipcbus_write_int(w,value);
}

static bool replay_key(const char*key){
	return !strcmp(key,"after")||!strcmp(key,"limit");
}

static int replay(ipcbus_kcall*call,void*data){
	(void)data;
	ipcbus_view req=ipcbus_kcall_request(call);
	if(ipcbus_view_type(req)!=IPCBUS_TYPE_MAP)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(req);i++){
		const char*key=ipcbus_view_key_at(req,i,NULL);
		if(!key||!replay_key(key))return -EINVAL;
	}
	int64_t after_value,limit_value=EVENT_PAGE_MAX;
	if(!ipcbus_view_int(ipcbus_view_get(req,"after"),&after_value)||after_value<0)return -EINVAL;
	ipcbus_view limit=ipcbus_view_get(req,"limit");
	if(limit.at&&(!ipcbus_view_int(limit,&limit_value)||limit_value<1||
		limit_value>EVENT_PAGE_MAX))return -EINVAL;
	uint64_t after=(uint64_t)after_value;
	kernel_event*copy=malloc(sizeof(*copy)*(size_t)limit_value);
	if(!copy)return -ENOMEM;
	size_t total=0;
	uint64_t oldest,newest;
	uintn_t flags=spinlock_lock_irqsave(&event_lock);
	newest=sequence;
	oldest=journal_count?journal[journal_head].seq:sequence+1;
	if(after>newest){spinlock_unlock_irqrestore(&event_lock,flags);free(copy);return -EINVAL;}
	if(after+1<oldest){spinlock_unlock_irqrestore(&event_lock,flags);free(copy);return -EOVERFLOW;}
	if(journal_count){
		size_t first=after+1<=oldest?0:(size_t)(after+1-oldest);
		for(size_t i=first;i<journal_count&&total<(size_t)limit_value;i++)
			copy[total++]=journal[(journal_head+i)%EVENT_SLOTS];
	}
	spinlock_unlock_irqrestore(&event_lock,flags);
	ipcbus_writer out,row;
	ipcbus_writer_init(&out,NULL,0);
	ipcbus_writer_init(&row,NULL,0);
	size_t written=0;
	uint64_t next=0;
	ipcbus_write_map_begin(&out);
	ipcbus_write_key(&out,"oldest");ipcbus_write_int(&out,oldest);
	ipcbus_write_key(&out,"newest");ipcbus_write_int(&out,newest);
	ipcbus_write_key(&out,"events");ipcbus_write_array_begin(&out);
	for(;written<total;written++){
		const void*value;
		size_t len;
		ipcbus_writer_reset(&row);
		write_event(&row,&copy[written]);
		if(ipcbus_writer_finish(&row,&value,&len))break;
		if(out.len+len>EVENT_PAGE_BYTES)break;
		if(ipcbus_write_view(&out,ipcbus_view_root(value,len,NULL)))break;
		next=copy[written].seq;
	}
	ipcbus_write_array_end(&out);
	ipcbus_write_key(&out,"next");
	if(written<total)ipcbus_write_int(&out,next);
	else ipcbus_write_null(&out);
	ipcbus_write_map_end(&out);
	const void*reply_data;
	size_t reply_len;
	int r=ipcbus_writer_finish(&out,&reply_data,&reply_len);
	if(!r)r=ipcbus_kcall_reply(call,reply_data,reply_len);
	ipcbus_writer_fini(&row);
	ipcbus_writer_fini(&out);
	free(copy);
	return r?-r:0;
}

static void uevent_init(void){
	ipcbus_kchannel*ch=NULL;
	ipcbus_kproperty*sequence_prop=NULL,*oldest_prop=NULL,*dropped_prop=NULL;
	ipcbus_kmethod*replay_method=NULL;
	int r=ipcbus_kchannel_create("/kernel/uevent","Events",&ch);
	if(!r)r=ipcbus_kchannel_set_perm(ch,0,0,0444,NULL,0);
	if(!r)r=ipcbus_kproperty_create_lazy("/kernel/uevent","Sequence",IPCBUS_PROP_READONLY,0444,
		NULL,read_event_property,(void*)EVENT_PROP_SEQUENCE,&sequence_prop);
	if(!r)r=ipcbus_kproperty_create_lazy("/kernel/uevent","OldestSequence",IPCBUS_PROP_READONLY,0444,
		NULL,read_event_property,(void*)EVENT_PROP_OLDEST,&oldest_prop);
	if(!r)r=ipcbus_kproperty_create_lazy("/kernel/uevent","Dropped",IPCBUS_PROP_READONLY,0444,
		NULL,read_event_property,(void*)EVENT_PROP_DROPPED,&dropped_prop);
	if(!r)r=ipcbus_kmethod_create_mode("/kernel/uevent","Replay",0,0555,replay,NULL,&replay_method);
	if(r){
		ipcbus_kmethod_destroy(replay_method);
		ipcbus_kproperty_destroy(dropped_prop);
		ipcbus_kproperty_destroy(oldest_prop);
		ipcbus_kproperty_destroy(sequence_prop);
		ipcbus_kchannel_destroy(ch);
		log_error("uevent objects: %s",strerror(r));
		return;
	}
	__atomic_store_n(&channel,ch,__ATOMIC_RELEASE);
}
REGISTER_TASK_INIT(uevent_init);

static void uevent_start(void){
	if(!channel)return;
	__atomic_store_n(&delivery_started,true,__ATOMIC_RELEASE);
	queue_delayed_work(system_wq,&event_work,1);
}
REGISTER_PROBE_INIT(uevent_start);

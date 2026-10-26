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

#define EVENT_SLOTS 512
typedef struct kernel_event{
	uint64_t seq;
	char action[8],path[256],subsystem[32],id[128],driver[64],env[512];
	size_t envlen;
}kernel_event;

static kernel_event events[EVENT_SLOTS];
static unsigned head,count;
static uint64_t sequence;
static spinlock event_lock=spinlock_initiator;
static ipcbus_kchannel*channel;
static bool delivery;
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

int kernel_uevent(const char*action,const char*path,const char*subsystem,
	const char*id,const char*driver,const char*const*env,size_t nenv){
	static const char*const actions[]={"add","remove","change","bind","unbind","online","offline","move"};
	bool valid=false;
	for(unsigned i=0;i<ARRAY_SIZE(actions);i++)if(!strcmp(action,actions[i]))valid=true;
	if(!valid)return EINVAL;
	if(!kernel_uevent_listening())return 0;
	kernel_event event={0};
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
	uintn_t flags=spinlock_lock_irqsave(&event_lock);
	event.seq=++sequence;
	if(count==EVENT_SLOTS){head=(head+1)%EVENT_SLOTS;count--;}
	events[(head+count++)%EVENT_SLOTS]=event;
	spinlock_unlock_irqrestore(&event_lock,flags);
	if(__atomic_load_n(&delivery,__ATOMIC_ACQUIRE))queue_delayed_work(system_wq,&event_work,1);
	return 0;
}

static void publish_events(work_struct*work){
	(void)work;
	for(;;){
		kernel_event event;
		uintn_t flags=spinlock_lock_irqsave(&event_lock);
		if(!count){spinlock_unlock_irqrestore(&event_lock,flags);break;}
		event=events[head];head=(head+1)%EVENT_SLOTS;count--;
		spinlock_unlock_irqrestore(&event_lock,flags);
		ipcbus_writer w;
		const void*data;
		size_t len;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"ACTION");ipcbus_write_string(&w,event.action);
		ipcbus_write_key(&w,"DEVPATH");ipcbus_write_string(&w,event.path);
		ipcbus_write_key(&w,"SUBSYSTEM");ipcbus_write_string(&w,event.subsystem);
		ipcbus_write_key(&w,"DEVICE");ipcbus_write_string(&w,event.id);
		ipcbus_write_key(&w,"DRIVER");ipcbus_write_string(&w,event.driver);
		ipcbus_write_key(&w,"SEQNUM");ipcbus_write_int(&w,event.seq);
		ipcbus_write_key(&w,"ENV");ipcbus_write_array_begin(&w);
		for(size_t at=0;at<event.envlen;at+=strlen(event.env+at)+1)ipcbus_write_string(&w,event.env+at);
		ipcbus_write_array_end(&w);
		ipcbus_write_map_end(&w);
		if(!ipcbus_writer_finish(&w,&data,&len))(void)ipcbus_kchannel_send(channel,data,len);
		ipcbus_writer_fini(&w);
	}
}

void kernel_uevent_flush(void){
	if(channel){queue_delayed_work(system_wq,&event_work,0);flush_delayed_work(&event_work);}
}

static void uevent_init(void){
	ipcbus_kchannel*ch=NULL;
	int r=ipcbus_kchannel_create("/kernel/uevent","Events",&ch);
	if(!r)r=ipcbus_kchannel_set_perm(ch,0,0,0444,NULL,0);
	if(r){ipcbus_kchannel_destroy(ch);log_error("uevent channel: %s",strerror(r));return;}
	__atomic_store_n(&channel,ch,__ATOMIC_RELEASE);
}
REGISTER_TASK_INIT(uevent_init);

static void uevent_start(void){
	if(!channel)return;
	__atomic_store_n(&delivery,true,__ATOMIC_RELEASE);
	queue_delayed_work(system_wq,&event_work,1);
}
REGISTER_PROBE_INIT(uevent_start);

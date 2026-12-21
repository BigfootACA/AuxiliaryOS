// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "trace"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<aux/trace.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/trace.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/pid.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#ifdef CONFIG_SELFTEST
#include<kernel/tests/selftest.h>
#endif

struct trace_record{
	uint64_t ns;
	pid_t tid,other;
	unsigned cpu;
	unsigned len;
	char text[AUX_TRACE_MARK_MAX];
};

static spinlock trace_lock=spinlock_initiator;
static struct trace_record records[AUX_TRACE_CAPACITY];
static unsigned head,count;
static int64_t capture,dropped;
static uint64_t last_ns;
bool system_trace_active;

/* The timestamp and insertion are serialized across both producers. */
static int trace_append_locked(unsigned cpu,pid_t tid,pid_t other,const char*text,unsigned len){
	timespec ts;
	if(!system_trace_enabled())return -ENODATA;
	if(!timer_read_timespec(&ts))return -ENODEV;
	uint64_t ns=(uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
	last_ns=MAX(last_ns,ns);
	struct trace_record*row=&records[head];
	row->ns=last_ns;
	row->cpu=cpu;
	row->tid=tid;
	row->other=other;
	row->len=len;
	if(len)memcpy(row->text,text,len);
	head=(head+1)%AUX_TRACE_CAPACITY;
	if(count<AUX_TRACE_CAPACITY)count++;
	else if(dropped<INT64_MAX)dropped++;
	return 0;
}

void system_trace_switch(unsigned cpu,pid_t prev,pid_t next){
	uintn_t flags=spinlock_lock_irqsave(&trace_lock);
	trace_append_locked(cpu,prev,next,NULL,0);
	spinlock_unlock_irqrestore(&trace_lock,flags);
}

static bool trace_allowed(ipcbus_kcall*call){
	ipcbus_kread read;
	ipcbus_kcall_read(call,&read);
	if(read.kernel)return true;
	if(!read.ptrace.valid||read.ptrace.uid||read.ptrace.euid||!ns_capable(NULL,NS_CAP_SYS_ADMIN))
		return false;
	pid_namespace*ns=pid_ns_active_get(task_current());
	bool initial=ns==pid_ns_initial();
	pid_ns_put(ns);
	return initial;
}

static int trace_start_locked(void){
	if(capture==INT64_MAX)return -EOVERFLOW;
	if(system_trace_enabled())return -EBUSY;
	capture++;
	head=count=0;
	dropped=0;
	last_ns=0;
	__atomic_store_n(&system_trace_active,true,__ATOMIC_RELAXED);
	return 0;
}

static int trace_start(ipcbus_kcall*call,void*priv){
	(void)priv;
	if(!trace_allowed(call))return -EPERM;
	if(!ipcbus_view_is_null(ipcbus_kcall_request(call)))return -EINVAL;
	if(!timer_is_initialized())return -ENODEV;
	uintn_t flags=spinlock_lock_irqsave(&trace_lock);
	int r=trace_start_locked();
	spinlock_unlock_irqrestore(&trace_lock,flags);
	return r;
}

#ifdef CONFIG_SELFTEST
static int trace_capture_limit_selftest(void){
	uintn_t flags=spinlock_lock_irqsave(&trace_lock);
	if(system_trace_enabled()){
		spinlock_unlock_irqrestore(&trace_lock,flags);
		return EBUSY;
	}
	int64_t saved_capture=capture,saved_dropped=dropped;
	unsigned saved_head=head,saved_count=count;
	uint64_t saved_ns=last_ns;
	capture=INT64_MAX-1;
	bool last=!trace_start_locked()&&capture==INT64_MAX&&system_trace_enabled();
	bool active=trace_start_locked()==-EOVERFLOW&&capture==INT64_MAX&&system_trace_enabled();
	__atomic_store_n(&system_trace_active,false,__ATOMIC_RELAXED);
	head=count=1;
	dropped=2;
	last_ns=3;
	bool stopped=trace_start_locked()==-EOVERFLOW&&capture==INT64_MAX&&!system_trace_enabled()&&
		head==1&&count==1&&dropped==2&&last_ns==3;
	__atomic_store_n(&system_trace_active,false,__ATOMIC_RELAXED);
	capture=saved_capture;
	dropped=saved_dropped;
	head=saved_head;
	count=saved_count;
	last_ns=saved_ns;
	spinlock_unlock_irqrestore(&trace_lock,flags);
	unsigned passed=last+active+stopped;
	log_info("trace capture limit self test done: %u passed, %u failed",passed,3-passed);
	return passed==3?0:EIO;
}
REGISTER_DRIVER_SELFTEST(trace_capture_limit,"trace-capture-limit",
	"trace capture ID exhaustion",trace_capture_limit_selftest,SELFTEST_EXPLICIT);
#endif

static int trace_stop(ipcbus_kcall*call,void*priv){
	(void)priv;
	if(!trace_allowed(call))return -EPERM;
	if(!ipcbus_view_is_null(ipcbus_kcall_request(call)))return -EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&trace_lock);
	int r=system_trace_enabled()?0:-EALREADY;
	__atomic_store_n(&system_trace_active,false,__ATOMIC_RELAXED);
	spinlock_unlock_irqrestore(&trace_lock,flags);
	return r;
}

static int trace_mark(ipcbus_kcall*call,void*priv){
	(void)priv;
	if(!trace_allowed(call))return -EPERM;
	size_t len;
	const char*text=ipcbus_view_string(ipcbus_kcall_request(call),&len);
	if(!text||!len)return -EINVAL;
	if(len>AUX_TRACE_MARK_MAX)return -EMSGSIZE;
	for(size_t i=0;i<len;i++)if(text[i]<' '||text[i]>'~')return -EINVAL;
	pid_t tid,tgid;
	ipcbus_kcall_sender(call,&tid,&tgid,NULL);
	if(tid<=0||tgid<=0)return -EPERM;
	uintn_t flags=spinlock_lock_irqsave(&trace_lock);
	int r=trace_append_locked(cpu_get_current()->index,tid,tgid,text,len);
	spinlock_unlock_irqrestore(&trace_lock,flags);
	return r;
}

static void trace_write_record(ipcbus_writer*w,const struct trace_record*row){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ts_ns");ipcbus_write_int(w,row->ns);
	ipcbus_write_key(w,"cpu");ipcbus_write_int(w,row->cpu);
	ipcbus_write_key(w,"tid");ipcbus_write_int(w,row->tid);
	if(row->len){
		ipcbus_write_key(w,"tgid");ipcbus_write_int(w,row->other);
		ipcbus_write_key(w,"text");ipcbus_write_stringn(w,row->text,row->len);
	}else{
		ipcbus_write_key(w,"next_tid");ipcbus_write_int(w,row->other);
	}
	ipcbus_write_map_end(w);
}

static int trace_read(ipcbus_kcall*call,void*priv){
	(void)priv;
	if(!trace_allowed(call))return -EPERM;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t id,offset,lost=0;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||ipcbus_view_count(request)!=2||
	   !ipcbus_view_int(ipcbus_view_get(request,"capture"),&id)||id<0||
	   !ipcbus_view_int(ipcbus_view_get(request,"offset"),&offset)||offset<0||(!id&&offset))
		return -EINVAL;
	struct trace_record*page=malloc(AUX_TRACE_PAGE*sizeof(*page));
	if(!page)return -ENOMEM;
	unsigned total=0,n=0;
	int r=0;
	uintn_t flags=spinlock_lock_irqsave(&trace_lock);
	if(id&&id!=capture)r=-ESTALE;
	else if(system_trace_enabled())r=-EBUSY;
	else if(!capture)r=-ENODATA;
	else if(offset>count)r=-ERANGE;
	else{
		id=capture;
		lost=dropped;
		total=count;
		n=MIN(total-(unsigned)offset,AUX_TRACE_PAGE);
		unsigned i=(head+AUX_TRACE_CAPACITY-total+(unsigned)offset)%AUX_TRACE_CAPACITY;
		for(unsigned j=0;j<n;j++,i=(i+1)%AUX_TRACE_CAPACITY)page[j]=records[i];
	}
	spinlock_unlock_irqrestore(&trace_lock,flags);
	if(!r){
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"capture");ipcbus_write_int(&w,id);
		ipcbus_write_key(&w,"count");ipcbus_write_int(&w,total);
		ipcbus_write_key(&w,"dropped");ipcbus_write_int(&w,lost);
		ipcbus_write_key(&w,"events");ipcbus_write_array_begin(&w);
		for(unsigned i=0;i<n;i++)trace_write_record(&w,&page[i]);
		ipcbus_write_array_end(&w);
		ipcbus_write_map_end(&w);
		r=-kobject_bus_reply(call,&w);
		ipcbus_writer_fini(&w);
	}
	free(page);
	return r;
}

static void trace_init(void){
	const struct{const char*name;ipcbus_kmethod_fn fn;} methods[]={
		{"Start",trace_start},{"Stop",trace_stop},{"Mark",trace_mark},{"Read",trace_read},
	};
	ipcbus_kmethod*registered[ARRAY_SIZE(methods)];
	for(unsigned i=0;i<ARRAY_SIZE(methods);i++){
		int r=ipcbus_kmethod_create_group(AUX_TRACE_PATH,methods[i].name,
			IPCBUS_REG_SECRET,0,0500,methods[i].fn,NULL,&registered[i]);
		if(!r)continue;
		while(i)ipcbus_kmethod_destroy(registered[--i]);
		log_error("trace methods: %s",strerror(r));
		return;
	}
}
REGISTER_TASK_INIT(trace_init);

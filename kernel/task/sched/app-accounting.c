// SPDX-License-Identifier: LGPL-3.0-or-later
#include"sched-private.h"
#include<app-accounting.h>
#include<kernel/ns/capable.h>
#include<kernel/task/app-accounting.h>

/* The scheduler lock covers the CPU cursors and cumulative counters. */
static uint64_t app_ms[APP_UID_END-APP_UID_BASE];
static uint64_t busy_ms;

static bool app_uid_valid(uid_t uid){
	return uid>=APP_UID_BASE&&uid<APP_UID_END;
}

static uint64_t account_add(uint64_t total,uint64_t elapsed){
	return total+MIN(elapsed,(uint64_t)INT64_MAX-total);
}

static void account_to(sched_cpu*sc,uint64_t now){
	if(!sc->app_running||now<=sc->app_at_ms)return;
	uint64_t delta=now-sc->app_at_ms;
	busy_ms=account_add(busy_ms,delta);
	if(app_uid_valid(sc->app_uid)){
		uint64_t*i=&app_ms[sc->app_uid-APP_UID_BASE];
		*i=account_add(*i,delta);
	}
	sc->app_at_ms=now;
}

void sched_app_account_switch(sched_cpu*sc,const task*next){
	uint64_t now=timer_read_milliseconds();
	account_to(sc,now);
	sc->app_at_ms=now;
	sc->app_running=!next->is_idle;
	sc->app_uid=next->uid;
}

void sched_app_account_uid_changed(task*t){
	sched_cpu*sc=sched_cpu_get(cpu_get_current());
	if(sc&&sc->app_running&&sc->app_uid!=t->uid)
		sched_app_account_switch(sc,t);
}

int app_cpu_time_call(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_kread caller;
	ipcbus_writer w;
	uid_t uids[APP_CPU_MAX_UIDS];
	uint64_t elapsed[APP_CPU_MAX_UIDS],now,busy;
	const void*data;
	size_t length,count=ipcbus_view_count(request);
	int r;
	(void)priv;
	ipcbus_kcall_read(call,&caller);
	if(caller.kernel||!caller.ptrace.valid||caller.uid||caller.ptrace.uid||
	   !(caller.ptrace.effective&(1ULL<<NS_CAP_SYS_ADMIN)))return -EACCES;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_ARRAY||count>APP_CPU_MAX_UIDS||
	   ipcbus_kcall_nfiles(call))return -EINVAL;
	for(size_t i=0;i<count;i++){
		int64_t uid;
		if(!ipcbus_view_int(ipcbus_view_at(request,i),&uid)||
		   uid<APP_UID_BASE||uid>=APP_UID_END)return -EINVAL;
		uids[i]=(uid_t)uid;
		for(size_t j=0;j<i;j++)if(uids[j]==uids[i])return -EINVAL;
	}
	sched_lock_acquire();
	now=timer_read_milliseconds();
	for(size_t i=0;i<SCHED_MAX_CPUS;i++)account_to(&sched_cpus[i],now);
	busy=busy_ms;
	for(size_t i=0;i<count;i++)elapsed[i]=app_ms[uids[i]-APP_UID_BASE];
	sched_lock_release();
	if(busy==INT64_MAX||now>INT64_MAX)return -EOVERFLOW;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"monotonic_ms");ipcbus_write_int(&w,now);
	ipcbus_write_key(&w,"busy_ms");ipcbus_write_int(&w,busy);
	ipcbus_write_key(&w,"app_ms");ipcbus_write_array_begin(&w);
	for(size_t i=0;i<count;i++)ipcbus_write_int(&w,elapsed[i]);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

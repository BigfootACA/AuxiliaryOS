/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Time namespace state and clock translation.
 */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/time.h>
#include<kernel/time/timer.h>
#include"../task/task.h"
#undef TAG
#define TAG "ns"

#define NSEC_PER_SEC 1000000000LL
#define TIME_SEC_MAX (INT64_MAX/NSEC_PER_SEC)

static time_namespace time_initial={
	.ns={.state=NS_LIVE,.refs=1},
	.frozen=true,
};

static int time_create(ns_common*parent,ns_common**out){
	time_namespace*ns=calloc(1,sizeof(*ns));
	time_namespace*old;
	if(!ns)RET(ENOMEM);
	spinlock_init(&ns->lock);
	if(parent){
		old=container_of(parent,time_namespace,ns);
		spinlock_lock(&old->lock);
		ns->monotonic=old->monotonic;
		ns->boottime=old->boottime;
		spinlock_unlock(&old->lock);
	}
	*out=&ns->ns;
	return 0;
}

static void time_release(ns_common*common){
	free(container_of(common,time_namespace,ns));
}

static const ns_ops time_ops={
	.create=time_create,
	.release=time_release,
};

static namespace_type namespace_type_time={
	.name="time",
	.clone_flag=CLONE_NEWTIME,
	.index=NS_TIME,
	.enabled=true,
	.initial=&time_initial.ns,
	.ops=&time_ops,
};
REGISTER_NAMESPACE(time);

static time_namespace*from_proxy(nsproxy*proxy,bool children){
	ns_common*common=children?proxy->time_for_children:proxy->ns[NS_TIME];
	ns_get(common);
	nsproxy_put(proxy);
	return common?container_of(common,time_namespace,ns):NULL;
}

time_namespace*time_ns_current(void){
	task*tsk=task_current();
	nsproxy*proxy;
	if(!tsk||!(proxy=task_nsproxy_get(tsk)))return NULL;
	return from_proxy(proxy,false);
}

time_namespace*time_ns_task(task*tsk){
	nsproxy*proxy;
	if(!tsk||!(proxy=task_nsproxy_get(tsk)))return NULL;
	return from_proxy(proxy,false);
}

time_namespace*time_ns_for_children(task*tsk){
	nsproxy*proxy;
	if(!tsk||!(proxy=task_nsproxy_get(tsk)))return NULL;
	return from_proxy(proxy,true);
}

int time_ns_offset(time_namespace*ns,clockid_t clock,time_offset*out){
	time_offset*offset;
	if(!out)RET(EINVAL);
	memzero(out,sizeof(*out));
	if(!ns)return 0;
	switch(clock){
		case CLOCK_MONOTONIC:
		case CLOCK_MONOTONIC_COARSE:offset=&ns->monotonic;break;
		case CLOCK_BOOTTIME:offset=&ns->boottime;break;
		default:return 0;
	}
	spinlock_lock(&ns->lock);
	*out=*offset;
	spinlock_unlock(&ns->lock);
	return 0;
}

uint64_t time_ns_add_boottime(uint64_t nanoseconds){
	time_namespace*ns;
	time_offset offset={0};
	uint64_t delta;
	if(!(ns=time_ns_current()))return nanoseconds;
	(void)time_ns_offset(ns,CLOCK_BOOTTIME,&offset);
	ns_put(&ns->ns);
	if(offset.sec>=0){
		delta=(uint64_t)offset.sec*UINT64_C(1000000000);
		if(UINT64_MAX-delta<(uint64_t)offset.nsec)return UINT64_MAX;
		delta+=(uint64_t)offset.nsec;
		return UINT64_MAX-nanoseconds<delta?UINT64_MAX:nanoseconds+delta;
	}
	delta=(uint64_t)(-(offset.sec+1))+1U;
	delta*=UINT64_C(1000000000);
	if(delta<(uint64_t)offset.nsec)delta=0;
	else delta-=(uint64_t)offset.nsec;
	return nanoseconds<delta?0:nanoseconds-delta;
}

static int validate_offset(const time_offset*offset,clockid_t clock){
	timespec now;
	int64_t sec;
	if(!offset)RET(EINVAL);
	if(offset->nsec<0||offset->nsec>=NSEC_PER_SEC)RET(EINVAL);
	if(offset->sec>TIME_SEC_MAX||offset->sec<-TIME_SEC_MAX)RET(EINVAL);
	if(clock==CLOCK_MONOTONIC||clock==CLOCK_BOOTTIME){
		if(!timer_read_timespec(&now))RET(ENODEV);
	}else RET(EINVAL);
	if(__builtin_add_overflow(now.tv_sec,offset->sec,&sec))RET(EINVAL);
	if(sec<0||sec>TIME_SEC_MAX/2)RET(EINVAL);
	return 0;
}

int time_ns_set_offsets(time_namespace*ns,const time_offset*monotonic,
	const time_offset*boottime){
	int r;
	if(!ns)RET(EINVAL);
	if(!monotonic&&!boottime)RET(EINVAL);
	if(monotonic&&(r=validate_offset(monotonic,CLOCK_MONOTONIC))!=0)return r;
	if(boottime&&(r=validate_offset(boottime,CLOCK_BOOTTIME))!=0)return r;
	spinlock_lock(&ns->lock);
	if(ns->frozen){
		spinlock_unlock(&ns->lock);
		RET(EACCES);
	}
	if(monotonic)ns->monotonic=*monotonic;
	if(boottime)ns->boottime=*boottime;
	spinlock_unlock(&ns->lock);
	return 0;
}

void time_ns_freeze(time_namespace*ns){
	if(!ns)return;
	spinlock_lock(&ns->lock);
	ns->frozen=true;
	spinlock_unlock(&ns->lock);
}

int time_namespace_apply(clockid_t clock,timespec*value){
	time_namespace*ns;
	time_offset offset;
	int64_t sec,nsec;
	int r;
	if(!value)RET(EINVAL);
	if(clock!=CLOCK_MONOTONIC&&clock!=CLOCK_MONOTONIC_COARSE&&
		clock!=CLOCK_BOOTTIME&&clock!=CLOCK_BOOTTIME_ALARM)return 0;
	if(!(ns=time_ns_current()))return 0;
	r=time_ns_offset(ns,clock,&offset);
	ns_put(&ns->ns);
	if(r)return r;
	if(!offset.sec&&!offset.nsec)return 0;
	if(__builtin_add_overflow(value->tv_sec,offset.sec,&sec)||
		__builtin_add_overflow(value->tv_nsec,offset.nsec,&nsec))
		RET(EOVERFLOW);
	if(nsec>=NSEC_PER_SEC){
		if(sec==INT64_MAX)RET(EOVERFLOW);
		sec++,nsec-=NSEC_PER_SEC;
	}else if(nsec<0){
		if(sec==INT64_MIN)RET(EOVERFLOW);
		sec--,nsec+=NSEC_PER_SEC;
	}
	value->tv_sec=sec,value->tv_nsec=nsec;
	return 0;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<time.h>
#include<sys/time.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/restart.h>
#include<kernel/task/syscall.h>
#include<kernel/ns/capable.h>
#include<kernel/time/timer.h>
#include<kernel/ns/time.h>
#include"syscall-time-private.h"

static intn_t sys_gettimeofday32(
	uintn_t result,uintn_t timezone,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm;
	timespec now;
	kernel_timeval32 value;
	struct timezone zone;
	task*current=task_current();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!result&&!timezone)return 0;
	if(unlikely(!current||!(mm=current->mm)))return -EFAULT;
	if(result){
		if((r=syscall_time_read(&now))!=0)return -r;
		if(now.tv_sec>INT32_MAX||now.tv_sec<INT32_MIN)return -EOVERFLOW;
		value.tv_sec=(int32_t)now.tv_sec;
		value.tv_usec=(int32_t)(now.tv_nsec/(int64_t)SYSCALL_TIME_NSEC_PER_USEC);
		if(mm_copy_to_user(mm,result,&value,sizeof(value))!=0)return -EFAULT;
	}
	if(timezone){
		syscall_time_get_timezone(&zone);
		if(mm_copy_to_user(mm,timezone,&zone,sizeof(zone))!=0)return -EFAULT;
	}
	return 0;
}

static intn_t sys_settimeofday32(
	uintn_t source,uintn_t timezone,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm;
	kernel_timeval32 wire;
	timespec value;
	struct timezone zone;
	task*current=task_current();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	/* usersns: global; this path changes host realtime. */
	if(!task_capable(task_current(),NS_CAP_SYS_TIME))return -EPERM;
	if(!source&&!timezone)return 0;
	if(unlikely(!current||!(mm=current->mm)))return -EFAULT;
	if(source){
		if(mm_copy_from_user(mm,&wire,source,sizeof(wire))!=0)return -EFAULT;
		if(wire.tv_usec<0||wire.tv_usec>=(int32_t)SYSCALL_TIME_USEC_PER_SEC)return -EINVAL;
		value.tv_sec=wire.tv_sec;
		value.tv_nsec=(int64_t)wire.tv_usec*(int64_t)SYSCALL_TIME_NSEC_PER_USEC;
	}
	if(timezone&&mm_copy_from_user(mm,&zone,timezone,sizeof(zone))!=0)
		return -EFAULT;
	if(source&&(r=syscall_time_set(&value))!=0)return -r;
	if(timezone)syscall_time_set_timezone(&zone);
	return 0;
}

static intn_t sys_clock_gettime(
	uintn_t clock,uintn_t result,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	int r=0;
	mm_struct*mm;
	timespec value;
	task*current=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	switch((clockid_t)(intn_t)clock){
		case CLOCK_REALTIME:r=syscall_time_read(&value);break;
		case CLOCK_MONOTONIC:
		case CLOCK_MONOTONIC_COARSE:
		case CLOCK_BOOTTIME:
			if(!timer_read_timespec(&value))r=ENODEV;
			break;
		default:return -EINVAL;
	}
	if(unlikely(r!=0))return -r;
	if(unlikely((r=time_namespace_apply((clockid_t)(intn_t)clock,&value))!=0))
		return -r;
	if(unlikely(!result||!current||!(mm=current->mm)))return -EFAULT;
	return mm_copy_to_user(mm,result,&value,sizeof(value))==0?0:-EFAULT;
}

static intn_t sys_clock_settime(
	uintn_t clock,uintn_t source,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm;
	timespec value;
	task*current=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((clockid_t)(intn_t)clock!=CLOCK_REALTIME)return -EINVAL;
	/* usersns: global; this path changes host realtime. */
	if(!task_capable(task_current(),NS_CAP_SYS_TIME))return -EPERM;
	if(unlikely(!source||!current||!(mm=current->mm)))return -EFAULT;
	if(mm_copy_from_user(mm,&value,source,sizeof(value))!=0)return -EFAULT;
	return -syscall_time_set(&value);
}

static intn_t sys_clock_getres(
	uintn_t clock,uintn_t result,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm;
	timespec value;
	task*current=task_current();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((r=syscall_time_resolution((clockid_t)(intn_t)clock,&value))!=0)return -r;
	if(!result)return 0;
	if(unlikely(!current||!(mm=current->mm)))return -EFAULT;
	return mm_copy_to_user(mm,result,&value,sizeof(value))==0?0:-EFAULT;
}

static int syscall_time_now(clockid_t clock,timespec*value){
	int r;
	switch(clock){
		case CLOCK_REALTIME:r=syscall_time_read(value);break;
		case CLOCK_MONOTONIC:
		case CLOCK_BOOTTIME:
			r=timer_read_timespec(value)?0:ENODEV;
			break;
		default:return EINVAL;
	}
	if(r)return r;
	return time_namespace_apply(clock,value);
}

/*
 * A relative request reports the remainder through rem each time a signal
 * interrupts it, as a handler may yet run before it is taken up again.
 */
static intn_t time_rest(mm_struct*mm,uintn_t req,uintn_t rem){
	timespec ts;
	uint64_t deadline,now;
	if(!syscall_restart_resume(&deadline)){
		if(mm_copy_from_user(mm,&ts,req,sizeof(ts))!=0)return -EFAULT;
		if(ts.tv_sec<0||ts.tv_nsec<0||ts.tv_nsec>=1000000000L)return -EINVAL;
		deadline=timer_deadline(timer_read_milliseconds(),timer_timespec_ms(ts.tv_sec,ts.tv_nsec));
	}
	if(deadline<=(now=timer_read_milliseconds()))return 0;
	if(task_msleep_interruptible(deadline-now)==0)return 0;
	if((now=timer_read_milliseconds())>=deadline)return 0;
	if(rem){
		ts=(timespec){
			.tv_sec=(time_t)((deadline-now)/1000),
			.tv_nsec=(int64_t)((deadline-now)%1000)*1000000,
		};
		if(mm_copy_to_user(mm,rem,&ts,sizeof(ts))!=0)return -EFAULT;
	}
	return -syscall_restart_mark_deadline(deadline);
}

static intn_t sys_nanosleep(
	uintn_t req,uintn_t rem,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	task*current=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	return current&&current->mm?time_rest(current->mm,req,rem):-EFAULT;
}

/*
 * clock_nanosleep: arm64 takes a 64-bit timespec here, so the time64 alias
 * is the same handler. An absolute request is simply made again.
 */
static intn_t sys_clock_nanosleep(
	uintn_t clock,uintn_t flags,uintn_t req,uintn_t rem,
	uintn_t a4,uintn_t a5
){
	int r;
	mm_struct*mm;
	timespec ts,now;
	uint64_t ms,deadline;
	task*current=task_current();
	(void)a4;(void)a5;
	if(flags&~(uintn_t)TIMER_ABSTIME)return -EINVAL;
	if(!current||!(mm=current->mm))return -EFAULT;
	if((r=syscall_time_now((clockid_t)(intn_t)clock,&now))!=0)return -r;
	if(!(flags&TIMER_ABSTIME))return time_rest(mm,req,rem);
	if(mm_copy_from_user(mm,&ts,req,sizeof(ts))!=0)return -EFAULT;
	if(ts.tv_sec<0||ts.tv_nsec<0||ts.tv_nsec>=1000000000L)return -EINVAL;
	// again, as the copy may have had to wait for the page
	if((r=syscall_time_now((clockid_t)(intn_t)clock,&now))!=0)return -r;
	int64_t sec=ts.tv_sec-now.tv_sec;
	int64_t nsec=ts.tv_nsec-now.tv_nsec;
	if(nsec<0)sec--,nsec+=1000000000L;
	if(sec<0||(sec==0&&nsec<=0))return 0;
	ms=timer_timespec_ms(sec,nsec);
	if(!ms)ms=1;
	deadline=timer_deadline(timer_read_milliseconds(),ms);
	if(task_msleep_interruptible(ms)==0||timer_read_milliseconds()>=deadline)return 0;
	return -syscall_restart_mark(SYSCALL_RESTART_NOHAND);
}

static intn_t sys_clock_gettime32(
	uintn_t clock,uintn_t result,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm;
	timespec value;
	kernel_timespec32 wire;
	task*current=task_current();
	int r=0;
	(void)a2;(void)a3;(void)a4;(void)a5;
	switch((clockid_t)(intn_t)clock){
		case CLOCK_REALTIME:r=syscall_time_read(&value);break;
		case CLOCK_MONOTONIC:
		case CLOCK_MONOTONIC_COARSE:
		case CLOCK_BOOTTIME:
			if(!timer_read_timespec(&value))r=ENODEV;
			break;
		default:return -EINVAL;
	}
	if(r)return -r;
	if((r=time_namespace_apply((clockid_t)(intn_t)clock,&value))!=0)return -r;
	if(value.tv_sec>INT32_MAX||value.tv_sec<INT32_MIN)return -EOVERFLOW;
	if(unlikely(!result||!current||!(mm=current->mm)))return -EFAULT;
	wire.tv_sec=(int32_t)value.tv_sec,wire.tv_nsec=(int32_t)value.tv_nsec;
	return mm_copy_to_user(mm,result,&wire,sizeof(wire))==0?0:-EFAULT;
}

static intn_t sys_clock_settime32(
	uintn_t clock,uintn_t source,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm;
	kernel_timespec32 wire;
	timespec value;
	task*current=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((clockid_t)(intn_t)clock!=CLOCK_REALTIME)return -EINVAL;
	/* usersns: global; this path changes host realtime. */
	if(!task_capable(task_current(),NS_CAP_SYS_TIME))return -EPERM;
	if(unlikely(!source||!current||!(mm=current->mm)))return -EFAULT;
	if(mm_copy_from_user(mm,&wire,source,sizeof(wire))!=0)return -EFAULT;
	value.tv_sec=wire.tv_sec,value.tv_nsec=wire.tv_nsec;
	return -syscall_time_set(&value);
}

static intn_t sys_clock_getres32(
	uintn_t clock,uintn_t result,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm;
	timespec value;
	kernel_timespec32 wire;
	task*current=task_current();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((r=syscall_time_resolution((clockid_t)(intn_t)clock,&value))!=0)return -r;
	if(!result)return 0;
	if(unlikely(!current||!(mm=current->mm)))return -EFAULT;
	wire.tv_sec=(int32_t)value.tv_sec,wire.tv_nsec=(int32_t)value.tv_nsec;
	return mm_copy_to_user(mm,result,&wire,sizeof(wire))==0?0:-EFAULT;
}

REGISTER_SYSCALL(clock_settime,SYS_clock_settime,"clock_settime",sys_clock_settime);
REGISTER_SYSCALL(clock_gettime,SYS_clock_gettime,"clock_gettime",sys_clock_gettime);
REGISTER_SYSCALL(clock_getres,SYS_clock_getres,"clock_getres",sys_clock_getres);
REGISTER_SYSCALL(nanosleep,SYS_nanosleep,"nanosleep",sys_nanosleep);
REGISTER_SYSCALL(clock_nanosleep,SYS_clock_nanosleep,"clock_nanosleep",sys_clock_nanosleep);
REGISTER_SYSCALL(clock_gettime64,SYS_clock_gettime64,"clock_gettime64",sys_clock_gettime);
REGISTER_SYSCALL(clock_settime64,SYS_clock_settime64,"clock_settime64",sys_clock_settime);
REGISTER_SYSCALL(clock_getres_time64,SYS_clock_getres_time64,"clock_getres_time64",sys_clock_getres);
REGISTER_SYSCALL(clock_nanosleep_time64,SYS_clock_nanosleep_time64,"clock_nanosleep_time64",sys_clock_nanosleep);
REGISTER_SYSCALL_INTERNAL(clock_settime32_compat,SYS_compat_clock_settime32,"clock_settime32",sys_clock_settime32);
REGISTER_SYSCALL_INTERNAL(clock_gettime32_compat,SYS_compat_clock_gettime32,"clock_gettime32",sys_clock_gettime32);
REGISTER_SYSCALL_INTERNAL(clock_getres32_compat,SYS_compat_clock_getres32,"clock_getres32",sys_clock_getres32);
REGISTER_SYSCALL_INTERNAL(gettimeofday32_compat,SYS_compat_gettimeofday32,"gettimeofday32",sys_gettimeofday32);
REGISTER_SYSCALL_INTERNAL(settimeofday32_compat,SYS_compat_settimeofday32,"settimeofday32",sys_settimeofday32);

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<time.h>
#include<sys/time.h>
#include<sys/timex.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/ns/capable.h>
#include"syscall-time-private.h"

static void import_timex64(
	time_discipline_request*destination,const kernel_timex64*source
){
	destination->modes=source->modes;
	destination->offset=source->offset;
	destination->freq=source->freq;
	destination->maxerror=source->maxerror;
	destination->esterror=source->esterror;
	destination->status=source->status;
	destination->constant=source->constant;
	destination->time_sec=source->time_sec;
	destination->time_subsec=source->time_usec;
	destination->tick=source->tick;
	destination->tai=source->tai;
}

static void export_timex64(
	kernel_timex64*destination,const time_discipline_request*source
){
	destination->modes=source->modes;
	destination->offset=source->offset;
	destination->freq=source->freq;
	destination->maxerror=source->maxerror;
	destination->esterror=source->esterror;
	destination->status=source->status;
	destination->constant=source->constant;
	destination->precision=syscall_time_precision();
	destination->tolerance=SYSCALL_TIME_MAX_FREQ_SCALED;
	destination->tai=syscall_time_tai();
	destination->time_sec=source->time_sec;
	destination->time_usec=source->time_subsec;
	destination->tick=source->tick;
	destination->ppsfreq=0;
	destination->jitter=0;
	destination->shift=0;
	destination->stabil=0;
	destination->jitcnt=0;
	destination->calcnt=0;
	destination->errcnt=0;
	destination->stbcnt=0;
	destination->tai=source->tai;
}

static void import_timex32(
	time_discipline_request*destination,const kernel_timex32*source
){
	destination->modes=source->modes;
	destination->offset=source->offset;
	destination->freq=source->freq;
	destination->maxerror=source->maxerror;
	destination->esterror=source->esterror;
	destination->status=source->status;
	destination->constant=source->constant;
	destination->time_sec=source->time.tv_sec;
	destination->time_subsec=source->time.tv_usec;
	destination->tick=source->tick;
	destination->tai=source->tai;
}

static int export_timex32(
	kernel_timex32*destination,const time_discipline_request*source
){
	if(source->time_sec>INT32_MAX||source->time_sec<INT32_MIN)RET(EOVERFLOW);
	destination->modes=source->modes;
	destination->offset=(int32_t)source->offset;
	destination->freq=(int32_t)source->freq;
	destination->maxerror=(int32_t)source->maxerror;
	destination->esterror=(int32_t)source->esterror;
	destination->status=source->status;
	destination->constant=(int32_t)source->constant;
	destination->precision=(int32_t)syscall_time_precision();
	destination->tolerance=(int32_t)SYSCALL_TIME_MAX_FREQ_SCALED;
	destination->tai=syscall_time_tai();
	destination->time.tv_sec=(int32_t)source->time_sec;
	destination->time.tv_usec=(int32_t)source->time_subsec;
	destination->tick=(int32_t)source->tick;
	destination->ppsfreq=0;
	destination->jitter=0;
	destination->shift=0;
	destination->stabil=0;
	destination->jitcnt=0;
	destination->calcnt=0;
	destination->errcnt=0;
	destination->stbcnt=0;
	destination->tai=source->tai;
	return 0;
}

static int time_adjust_checked(time_discipline_request*request){
	if(request->modes&&request->modes!=ADJ_OFFSET_SS_READ&&
		/* usersns: global; clock discipline changes host time. */
		!task_capable(task_current(),NS_CAP_SYS_TIME))return -EPERM;
	return syscall_time_adjust(request);
}

static intn_t sys_clock_adjtime64(uintn_t clock,uintn_t buffer,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	kernel_timex64 wire;
	time_discipline_request request={0};
	task*current=task_current();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((clockid_t)(intn_t)clock!=CLOCK_REALTIME)return -EINVAL;
	if(unlikely(!buffer||!current||!(mm=current->mm)))return -EFAULT;
	if(mm_copy_from_user(mm,&wire,buffer,sizeof(wire))!=0)return -EFAULT;
	import_timex64(&request,&wire);
	if((r=time_adjust_checked(&request))<0)return r;
	export_timex64(&wire,&request);
	if(mm_copy_to_user(mm,buffer,&wire,sizeof(wire))!=0)return -EFAULT;
	return r;
}

#if WORD_SIZE==8
static intn_t sys_adjtimex64(uintn_t buffer,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a5;
	return sys_clock_adjtime64(CLOCK_REALTIME,buffer,a1,a2,a3,a4);
}
#endif

static intn_t sys_clock_adjtime32(uintn_t clock,uintn_t buffer,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	kernel_timex32 wire;
	time_discipline_request request={0};
	task*current=task_current();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((clockid_t)(intn_t)clock!=CLOCK_REALTIME)return -EINVAL;
	if(unlikely(!buffer||!current||!(mm=current->mm)))return -EFAULT;
	if(mm_copy_from_user(mm,&wire,buffer,sizeof(wire))!=0)return -EFAULT;
	import_timex32(&request,&wire);
	if((r=time_adjust_checked(&request))<0)return r;
	if(export_timex32(&wire,&request)!=0)return -EOVERFLOW;
	if(mm_copy_to_user(mm,buffer,&wire,sizeof(wire))!=0)return -EFAULT;
	return r;
}

static intn_t sys_adjtimex32(uintn_t buffer,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a5;
	return sys_clock_adjtime32(CLOCK_REALTIME,buffer,a1,a2,a3,a4);
}

#if WORD_SIZE==8
REGISTER_SYSCALL(adjtimex,SYS_adjtimex,"adjtimex",sys_adjtimex64);
#endif
REGISTER_SYSCALL(clock_adjtime,SYS_clock_adjtime,"clock_adjtime",sys_clock_adjtime64);
REGISTER_SYSCALL(clock_adjtime64,SYS_clock_adjtime64,"clock_adjtime64",sys_clock_adjtime64);
REGISTER_SYSCALL_INTERNAL(adjtimex_time32_compat,SYS_compat_adjtimex_time32,"adjtimex_time32",sys_adjtimex32);
REGISTER_SYSCALL_INTERNAL(clock_adjtime32_compat,SYS_compat_clock_adjtime32,"clock_adjtime32",sys_clock_adjtime32);

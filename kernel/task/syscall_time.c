/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<time.h>
#include<reference/esr.h>
#include<context.h>
#include"task.h"
#include<platform.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/syscall.h>
#include<kernel/timer.h>
#include<kernel/rtc.h>

static intn_t sys_clock_gettime(
	uintn_t clock,uintn_t result,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	int r=0;
	mm_struct*mm;
	timespec time;
	task*current=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	switch((clockid_t)(intn_t)clock){
		case CLOCK_REALTIME:
			r=rtc_read_time(&time);
			break;
		case CLOCK_MONOTONIC:
		case CLOCK_BOOTTIME:
			if(!timer_read_timespec(&time))r=ENODEV;
			break;
		default:return -EINVAL;
	}
	if(unlikely(r!=0))return -r;
	if(unlikely(!result||!current||!(mm=current->mm)))return -EFAULT;
	return mm_copy_to_user(mm,result,&time,sizeof(time))==0?0:-EFAULT;
}

REGISTER_SYSCALL(
	clock_gettime,SYS_clock_gettime,"clock_gettime",sys_clock_gettime
);

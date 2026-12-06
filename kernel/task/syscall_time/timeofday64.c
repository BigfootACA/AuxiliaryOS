/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<time.h>
#include<sys/time.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/ns/capable.h>
#include"syscall-time-private.h"

static intn_t sys_gettimeofday64(
	uintn_t result,uintn_t timezone,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm;
	timespec now;
	kernel_timeval64 value;
	struct timezone zone;
	task*current=task_current();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!result&&!timezone)return 0;
	if(unlikely(!current||!(mm=current->mm)))return -EFAULT;
	if(result){
		if((r=syscall_time_read(&now))!=0)return -r;
		value.tv_sec=now.tv_sec;
		value.tv_usec=now.tv_nsec/(int64_t)SYSCALL_TIME_NSEC_PER_USEC;
		if(mm_copy_to_user(mm,result,&value,sizeof(value))!=0)return -EFAULT;
	}
	if(timezone){
		syscall_time_get_timezone(&zone);
		if(mm_copy_to_user(mm,timezone,&zone,sizeof(zone))!=0)return -EFAULT;
	}
	return 0;
}

static intn_t sys_settimeofday64(
	uintn_t source,uintn_t timezone,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm;
	kernel_timeval64 wire;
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
		if(wire.tv_usec<0||wire.tv_usec>=(int64_t)SYSCALL_TIME_USEC_PER_SEC)return -EINVAL;
		value.tv_sec=wire.tv_sec;
		value.tv_nsec=wire.tv_usec*(int64_t)SYSCALL_TIME_NSEC_PER_USEC;
	}
	if(timezone&&mm_copy_from_user(mm,&zone,timezone,sizeof(zone))!=0)
		return -EFAULT;
	if(source&&(r=syscall_time_set(&value))!=0)return -r;
	if(timezone)syscall_time_set_timezone(&zone);
	return 0;
}

REGISTER_SYSCALL(gettimeofday,SYS_gettimeofday,"gettimeofday",sys_gettimeofday64);
REGISTER_SYSCALL(settimeofday,SYS_settimeofday,"settimeofday",sys_settimeofday64);

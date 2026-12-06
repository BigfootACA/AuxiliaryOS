/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible reboot and kernel log system calls.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdbool.h>
#include<string.h>
#include<context.h>
#include"task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/core/reboot.h>
#include<kernel/core/kexec-linux.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>
#include<sys/reboot.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>

#define LINUX_REBOOT_MAGIC1       0xfee1deadU
#define LINUX_REBOOT_MAGIC2       672274793U
#define LINUX_REBOOT_MAGIC2A      85072278U
#define LINUX_REBOOT_MAGIC2B      369367448U
#define LINUX_REBOOT_MAGIC2C      537993216U
#define LINUX_REBOOT_CMD_RESTART  0x01234567U
#define LINUX_REBOOT_CMD_HALT     0xcdef0123U
#define LINUX_REBOOT_CMD_CAD_ON   0x89abcdefU
#define LINUX_REBOOT_CMD_CAD_OFF  0x00000000U
#define LINUX_REBOOT_CMD_POWER_OFF 0x4321fedcU
#define LINUX_REBOOT_CMD_RESTART2 0xa1b2c3d4U

#define SYSLOG_ACTION_CLOSE       0
#define SYSLOG_ACTION_OPEN        1
#define SYSLOG_ACTION_READ        2
#define SYSLOG_ACTION_READ_ALL    3
#define SYSLOG_ACTION_READ_CLEAR  4
#define SYSLOG_ACTION_CLEAR       5
#define SYSLOG_ACTION_SIZE_UNREAD 9
#define SYSLOG_ACTION_SIZE_BUFFER 10

static spinlock syslog_cursor_lock=spinlock_initiator;
static uint64_t syslog_cursor;
static bool ctrl_alt_del_reboots cdecl_attr_unused=true;

static mm_struct*system_mm(void){
	task*current=task_current();
	return current?current->mm:NULL;
}

static bool reboot_magic_valid(uint32_t first,uint32_t second){
	return first==LINUX_REBOOT_MAGIC1&&(
		second==LINUX_REBOOT_MAGIC2||second==LINUX_REBOOT_MAGIC2A||
		second==LINUX_REBOOT_MAGIC2B||second==LINUX_REBOOT_MAGIC2C
	);
}

static intn_t sys_reboot(
	uintn_t magic1,uintn_t magic2,uintn_t command,uintn_t argument,
	uintn_t a4,uintn_t a5
){
	char restart[256];
	int r;
	mm_struct*mm=system_mm();
	(void)a4;(void)a5;
	/* usersns: global; reboot changes host state. */
	if(!task_capable(task_current(),NS_CAP_SYS_BOOT))return -EPERM;
	if(!reboot_magic_valid((uint32_t)magic1,(uint32_t)magic2))return -EINVAL;
	switch((uint32_t)command){
		case LINUX_REBOOT_CMD_CAD_ON:ctrl_alt_del_reboots=true;return 0;
		case LINUX_REBOOT_CMD_CAD_OFF:ctrl_alt_del_reboots=false;return 0;
		case LINUX_REBOOT_CMD_RESTART:r=kern_reboot(REBOOT_REBOOT_WARM);break;
		case LINUX_REBOOT_CMD_HALT:r=kern_reboot(REBOOT_HALT);break;
		case LINUX_REBOOT_CMD_POWER_OFF:r=kern_reboot(REBOOT_POWER_OFF);break;
		case RB_SW_SUSPEND:r=kern_reboot(REBOOT_SUSPEND);break;
		case RB_KEXEC:r=kexec_linux_execute();break;
		case LINUX_REBOOT_CMD_RESTART2:
			if(!mm||!argument)return -EFAULT;
			r=mm_copy_str_from_user(mm,restart,argument,sizeof(restart));
			if(r!=0)return -r;
			r=kern_reboot_with(
				REBOOT_REBOOT_WARM,restart,strlen(restart)+1
			);
			break;
		default:return -EINVAL;
	}
	return r?-r:0;
}

static int syslog_copy(uint64_t*cursor,uintn_t destination,size_t length){
	char*line;
	mm_struct*mm=system_mm();
	size_t total=0,got;
	int r,result;
	if(!mm||(!destination&&length))return -EFAULT;
	if(unlikely(!(line=malloc(LOG_LINE_MAX))))return -ENOMEM;
	while(total<length){
		r=log_read_record(cursor,line,MIN((size_t)LOG_LINE_MAX,length-total),&got);
		if(r==EAGAIN||(r==EINVAL&&total))break;
		/* only a record longer than the whole buffer is handed over cut */
		if(r==EINVAL)r=log_read(cursor,line,MIN((size_t)LOG_LINE_MAX,length-total),&got);
		if(r!=0){result=total?(int)total:-r;goto out;}
		if(got&&mm_copy_to_user(mm,destination+total,line,got)!=0){
			result=total?(int)total:-EFAULT;
			goto out;
		}
		total+=got;
	}
	result=(int)total;
	out:
	free(line);
	return result;
}

/*
 * READ_ALL is a snapshot of the newest text that fits in the caller's
 * buffer. The binary ring can expand when timestamps and level prefixes are
 * formatted, so copying from the oldest record may fill the output before
 * reaching recent messages. Keep a sliding text window instead.
 */
static int syslog_copy_recent(uintn_t destination,size_t length){
	char*line;
	mm_struct*mm=system_mm();
	size_t capacity=MIN(length,(size_t)LOG_MAX_USAGE),formatted=0;
	size_t total=0,got,skip,offset,copy;
	uint64_t cursor=0,end;
	int r,result;
	if(!mm||(!destination&&length))return -EFAULT;
	if(!capacity)return 0;
	if(unlikely(!(line=malloc(LOG_LINE_MAX))))return -ENOMEM;
	end=log_stored_bytes();
	while(cursor<end){
		r=log_read(&cursor,line,LOG_LINE_MAX,&got);
		if(r==EAGAIN)break;
		if(unlikely(r!=0)){result=-r;goto out;}
		if(unlikely(formatted>SIZE_MAX-got))formatted=SIZE_MAX;
		else formatted+=got;
	}
	skip=formatted>capacity?formatted-capacity:0;
	cursor=0;
	while(cursor<end&&total<capacity){
		r=log_read(&cursor,line,LOG_LINE_MAX,&got);
		if(r==EAGAIN)break;
		if(unlikely(r!=0)){result=total?(int)total:-r;goto out;}
		if(skip>=got){
			skip-=got;
			continue;
		}
		offset=skip,skip=0;
		copy=MIN(got-offset,capacity-total);
		if(copy&&mm_copy_to_user(mm,destination+total,line+offset,copy)!=0){
			result=total?(int)total:-EFAULT;
			goto out;
		}
		total+=copy;
	}
	result=(int)total;
	out:
	free(line);
	return result;
}

static intn_t sys_syslog(
	uintn_t type,uintn_t buffer,uintn_t length,uintn_t a3,uintn_t a4,uintn_t a5
){
	uint64_t cursor;
	int result;
	(void)a3;(void)a4;(void)a5;
	if((intn_t)length<0)return -EINVAL;
	if((int)type!=SYSLOG_ACTION_SIZE_BUFFER&&
		(int)type!=SYSLOG_ACTION_READ_ALL&&
		/* usersns: global; the kernel log is host-wide. */
		!task_capable(task_current(),NS_CAP_SYSLOG))return -EPERM;
	if((result=security_syslog(type)))return -result;
	switch((int)type){
		case SYSLOG_ACTION_CLOSE:case SYSLOG_ACTION_OPEN:return 0;
		case SYSLOG_ACTION_READ:
			spinlock_lock(&syslog_cursor_lock);
			cursor=syslog_cursor;
			spinlock_unlock(&syslog_cursor_lock);
			result=syslog_copy(&cursor,buffer,(size_t)length);
			if(result>=0){
				spinlock_lock(&syslog_cursor_lock);
				if(cursor>syslog_cursor)syslog_cursor=cursor;
				spinlock_unlock(&syslog_cursor_lock);
			}
			return result;
		case SYSLOG_ACTION_READ_ALL:case SYSLOG_ACTION_READ_CLEAR:
			result=syslog_copy_recent(buffer,(size_t)length);
			if((int)type==SYSLOG_ACTION_READ_CLEAR&&result>=0){
				log_clear();
				spinlock_lock(&syslog_cursor_lock);
				syslog_cursor=log_stored_bytes();
				spinlock_unlock(&syslog_cursor_lock);
			}
			return result;
		case SYSLOG_ACTION_CLEAR:
			log_clear();
			spinlock_lock(&syslog_cursor_lock);
			syslog_cursor=log_stored_bytes();
			spinlock_unlock(&syslog_cursor_lock);
			return 0;
		case SYSLOG_ACTION_SIZE_UNREAD:
			spinlock_lock(&syslog_cursor_lock);
			cursor=syslog_cursor;
			spinlock_unlock(&syslog_cursor_lock);
			return (intn_t)MIN(
				log_stored_bytes()>cursor?log_stored_bytes()-cursor:0,
				(uint64_t)INT_MAX
			);
		case SYSLOG_ACTION_SIZE_BUFFER:return LOG_MAX_USAGE;
		default:return -EINVAL;
	}
}

REGISTER_SYSCALL(reboot,SYS_reboot,"reboot",sys_reboot);
REGISTER_SYSCALL(syslog,SYS_syslog,"syslog",sys_syslog);

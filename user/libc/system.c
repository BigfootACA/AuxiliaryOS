/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible system control calls.
 */

#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<errno.h>
#include<syscall.h>
#include<sys/reboot.h>
#include<sys/klog.h>

#if defined(__arm__)
#define SYS_reboot 88
#define SYS_syslog 103
#elif defined(__x86_64__)
#define SYS_reboot 169
#define SYS_syslog 103
#else
#define SYS_reboot 142
#define SYS_syslog 116
#endif

#define LINUX_REBOOT_MAGIC1  0xfee1deadU
#define LINUX_REBOOT_MAGIC2  672274793U
#define LINUX_REBOOT_RESTART2 0xa1b2c3d4U

static int system_result(intn_t result){
	if(result<0){errno=(int)-result;return -1;}
	errno=0;
	return (int)result;
}

int reboot(int command){
	return system_result(syscall(
		SYS_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,
		(uintn_t)(unsigned)command,0
	));
}

int reboot_with_arg(int command,const char*argument){
	unsigned request=argument?LINUX_REBOOT_RESTART2:(unsigned)command;
	return system_result(syscall(
		SYS_reboot,LINUX_REBOOT_MAGIC1,LINUX_REBOOT_MAGIC2,
		(uintn_t)request,(uintn_t)argument
	));
}

int klogctl(int type,char*buffer,int length){
	return system_result(syscall(
		SYS_syslog,(uintn_t)(intn_t)type,(uintn_t)buffer,
		(uintn_t)(intn_t)length
	));
}

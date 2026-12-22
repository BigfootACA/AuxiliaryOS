/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_CAPABILITY_H
#define _SYS_CAPABILITY_H

#include<stdint.h>

#define _LINUX_CAPABILITY_VERSION_3 0x20080522U

struct __user_cap_header_struct{
	uint32_t version;
	int32_t pid;
};

struct __user_cap_data_struct{
	uint32_t effective;
	uint32_t permitted;
	uint32_t inheritable;
};

#define CAP_CHOWN      0
#define CAP_DAC_OVERRIDE 1
#define CAP_DAC_READ_SEARCH 2
#define CAP_FOWNER     3
#define CAP_FSETID     4
#define CAP_KILL       5
#define CAP_SETGID     6
#define CAP_SETUID     7
#define CAP_SETPCAP    8
#define CAP_NET_ADMIN 12
#define CAP_NET_RAW   13
#define CAP_SYS_MODULE 16
#define CAP_NET_BIND_SERVICE 10
#define CAP_IPC_OWNER   15
#define CAP_IPC_LOCK 14
#define CAP_SYS_CHROOT 18
#define CAP_SYS_PTRACE 19
#define CAP_SYS_BOOT   22
#define CAP_SETFCAP   31
#define CAP_SYS_ADMIN 21
#define CAP_SYSLOG 34
#define CAP_SYS_TIME 25
#define CAP_AUDIT_READ 37
#define CAP_BLOCK_SUSPEND 36
#define CAP_LAST_CAP 40
#define CAP_SYS_RESOURCE 24
#define CAP_MKNOD 27

extern int capget(struct __user_cap_header_struct*header,
	struct __user_cap_data_struct*data);
extern int capset(struct __user_cap_header_struct*header,
	const struct __user_cap_data_struct*data);

#endif

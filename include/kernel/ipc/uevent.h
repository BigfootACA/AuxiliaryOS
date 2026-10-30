/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_IPC_UEVENT_H
#define _KERNEL_IPC_UEVENT_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

/* KEY=VALUE strings are copied before returning; no owner pointers escape. */
extern int kernel_uevent(const char*action,const char*path,const char*subsystem,
	const char*id,const char*driver,uint64_t instance,
	const char*const*env,size_t nenv);
extern uint64_t kernel_uevent_sequence(void);
extern bool kernel_uevent_listening(void);
extern void kernel_uevent_flush(void);
#endif

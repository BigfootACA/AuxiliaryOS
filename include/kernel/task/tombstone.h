/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TASK_TOMBSTONE_H
#define _KERNEL_TASK_TOMBSTONE_H
#include<kernel/task/context.h>
#ifdef __cplusplus
extern "C"{
#endif

/*
 * Record a fatal user fault before its task and address space are released.
 * The signal path calls this only for a default action that terminates.
 */
extern void tombstone_capture(
	cpu_context*ctx,int sig,int code,uintn_t address,bool self
);
/* Capture a live task's bounded register and stack sample; EBUSY means retry. */
extern int tombstone_trace(task*t);
/* Open the fixed directory after the initramfs and mounts have settled. */
extern void tombstone_init(void);

#ifdef __cplusplus
}
#endif
#endif

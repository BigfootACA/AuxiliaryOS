/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Pinned task handles shared by pidfd descriptors, waitid and clone3.
 */
#ifndef _KERNEL_TASK_PIDFD_H
#define _KERNEL_TASK_PIDFD_H
#include<defines.h>
#ifdef __cplusplus
extern "C"{
#endif
struct file;
struct task;

/* Install a pidfd for t and take the caller's task reference. */
extern int pidfd_create(struct task*t,int*out);
extern struct file*pidfd_file_new(struct task*t);
extern bool pidfd_is_file(const struct file*fo);
/* Referenced task pinned by a pidfd, or NULL for another descriptor type. */
extern struct task*pidfd_get_task(struct file*fo);
/* Wake every pidfd poller after a task becomes waitable. */
extern void pidfd_task_exit(struct task*tsk);
#ifdef __cplusplus
}
#endif
#endif

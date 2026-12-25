/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Descriptors that are events rather than files: eventfd, timerfd and
 * signalfd, each an anonymous file whose readiness poll and epoll see.
 */
#ifndef _KERNEL_TASK_SYSCALL_EVENT_PRIVATE_H
#define _KERNEL_TASK_SYSCALL_EVENT_PRIVATE_H
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<poll.h>
#include<context.h>
#include"../task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/syscall.h>
#include<kernel/task/restart.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>

/*
 * Give an event object to the process as a descriptor, readable and
 * writable, O_NONBLOCK and O_CLOEXEC from flags. On failure the object is
 * closed through ops, so the caller has nothing left to undo.
 */
extern intn_t event_publish(const file_operations*ops,void*object,const char*name,uintn_t flags);

// the current task's address space, NULL for a kernel task
extern mm_struct*event_mm(void);

#endif

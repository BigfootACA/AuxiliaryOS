/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TASK_SYSCALL_POLL_POLL_PRIVATE_H
#define KERNEL_TASK_SYSCALL_POLL_POLL_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<poll.h>
#include<context.h>
#include"../task.h"
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>
#include<kernel/task/signal.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>

typedef struct poll_timeout{
	bool finite;
	uint64_t milliseconds;
	uint64_t seconds;
	uint64_t nanoseconds;
}poll_timeout;

struct poll_timespec64{
	int64_t tv_sec;
	int64_t tv_nsec;
};

struct poll_timespec32{
	int32_t tv_sec;
	int32_t tv_nsec;
};

extern int poll_install_mask(mm_struct*mm,uintn_t address,uintn_t size,uint64_t*saved,bool*changed);
extern void poll_restore_mask(uint64_t saved,bool changed,bool defer);
extern int poll_run(struct pollfd*fds,nfds_t nfds,const poll_timeout*timeout);
extern int poll_timeout64(const struct poll_timespec64*ts,poll_timeout*out);
extern struct poll_timespec64 poll_now_timespec(void);
extern struct poll_timespec64 poll_remaining_timespec(const poll_timeout*timeout,struct poll_timespec64 start);
// the time a caller asked for, and what is left of it put back there; no address is no limit
extern int poll_timeout_import(mm_struct*mm,uintn_t user,bool time32,poll_timeout*timeout,struct poll_timespec64*started);
extern int poll_timeout_commit(mm_struct*mm,uintn_t user,bool time32,const poll_timeout*timeout,struct poll_timespec64 started);

#endif

/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_TASK_SIGNAL_GROUP_H
#define _KERNEL_TASK_SIGNAL_GROUP_H

#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/signal.h>

typedef struct task_group task_group;
struct task_group{
	spinlock lock;
	unsigned refs;
	size_t member_count;
	list_queue members;
	uint64_t user_runtime_ns;
	uint64_t system_runtime_ns;
	uint64_t pending;
	struct k_siginfo info[NSIG];
};

extern task_group*task_group_create(struct task*t);
extern int task_group_join(struct task*t,task_group*group);
extern void task_group_leave(struct task*t);
extern size_t task_group_member_count(const struct task*t);
extern void task_group_account_runtime(struct task*t);
extern void task_group_cputime_get(
	task_group*group,uint64_t*user_ns,uint64_t*system_ns
);

extern void signal_group_queue(task_group*group,int sig,const struct k_siginfo*info);
extern int signal_group_take(task_group*group,uint64_t mask,uint64_t blocked,struct k_siginfo*info);
extern uint64_t signal_group_pending_mask(task_group*group,uint64_t mask,uint64_t blocked);
extern bool signal_group_has_unblocked(task_group*group,int sig);
extern void signal_group_clear(task_group*group,uint64_t mask);
extern void signal_group_clear_stops(task_group*group);
extern struct task*signal_group_pick(task_group*group,int sig);

#endif

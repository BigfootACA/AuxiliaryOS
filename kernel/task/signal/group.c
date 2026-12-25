/* SPDX-License-Identifier: GPL-2.0-only */
#include"signal-group.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/memory.h>
#include"../task.h"

static void group_member_add(task_group*group,struct task*t){
	group->refs++;
	group->member_count++;
	t->group=group,t->group_member_reaped=false;
	list_queue_push(&group->members,&t->group_node);
}

static void group_member_remove(task_group*group,struct task*t){
	list_queue_remove(&group->members,&t->group_node);
	if(group->member_count)group->member_count--;
}

static void group_account_runtime_locked(task_group*group,struct task*t){
	if(t->group_runtime_accounted)return;
	t->group_runtime_accounted=true;
	group->runtime_ms+=__atomic_load_n(&t->runtime_ms,__ATOMIC_RELAXED);
}

size_t task_group_member_count(const struct task*t){
	task_group*group;
	size_t count;
	uintn_t flags;
	if(!t||!(group=t->group))return 0;
	flags=spinlock_lock_irqsave(&group->lock);
	count=group->member_count;
	spinlock_unlock_irqrestore(&group->lock,flags);
	return count;
}

void task_group_account_runtime(struct task*t){
	task_group*group;
	uintn_t flags;
	if(!t||t->group_runtime_accounted)return;
	group=t->group;
	if(!group){
		t->group_runtime_accounted=true;
		return;
	}
	flags=spinlock_lock_irqsave(&group->lock);
	group_account_runtime_locked(group,t);
	spinlock_unlock_irqrestore(&group->lock,flags);
}

task_group*task_group_create(struct task*t){
	task_group*group;
	uintn_t flags;
	if(unlikely(!t))EPRET(EINVAL);
	if(unlikely(!(group=kvzalloc(sizeof(*group)))))EPRET(ENOMEM);
	spinlock_init(&group->lock);
	flags=spinlock_lock_irqsave(&group->lock);
	group_member_add(group,t);
	spinlock_unlock_irqrestore(&group->lock,flags);
	return group;
}

int task_group_join(struct task*t,task_group*group){
	uintn_t flags;
	if(unlikely(!t||!group))RET(EINVAL);
	if(t->group==group)return 0;
	task_group_leave(t);
	flags=spinlock_lock_irqsave(&group->lock);
	group_member_add(group,t);
	spinlock_unlock_irqrestore(&group->lock,flags);
	return 0;
}

void task_group_reap(struct task*t){
	task_group*group;
	uintn_t flags;
	if(unlikely(!t||!(group=t->group)))return;
	task_group_account_runtime(t);
	flags=spinlock_lock_irqsave(&group->lock);
	if(!t->group_member_reaped){
		group_member_remove(group,t);
		t->group_member_reaped=true;
	}
	spinlock_unlock_irqrestore(&group->lock,flags);
}

void task_group_leave(struct task*t){
	task_group*group;
	bool release=false;
	uintn_t flags;
	if(unlikely(!t||!(group=t->group)))return;
	flags=spinlock_lock_irqsave(&group->lock);
	if(!t->group_member_reaped)group_member_remove(group,t);
	t->group=NULL;
	release=!--group->refs;
	spinlock_unlock_irqrestore(&group->lock,flags);
	if(release)kvfree(group);
}

void signal_group_queue(task_group*group,int sig,const struct k_siginfo*info){
	uintn_t flags;
	if(unlikely(!group||sig<=0||sig>NSIG))return;
	flags=spinlock_lock_irqsave(&group->lock);
	group->pending|=sigmask(sig);
	if(info)group->info[sig-1]=*info;
	else memzero(&group->info[sig-1],sizeof(group->info[sig-1]));
	spinlock_unlock_irqrestore(&group->lock,flags);
}

int signal_group_take(task_group*group,uint64_t mask,uint64_t blocked,struct k_siginfo*info){
	uint64_t ready;
	uintn_t flags;
	int sig;
	if(unlikely(!group))return 0;
	flags=spinlock_lock_irqsave(&group->lock);
	ready=group->pending&mask&~blocked;
	if(!ready){
		spinlock_unlock_irqrestore(&group->lock,flags);
		return 0;
	}
	sig=__builtin_ctzll(ready)+1;
	if(info)*info=group->info[sig-1];
	group->pending&=~sigmask(sig);
	spinlock_unlock_irqrestore(&group->lock,flags);
	return sig;
}

uint64_t signal_group_pending_mask(task_group*group,uint64_t mask,uint64_t blocked){
	uint64_t ready;
	uintn_t flags;
	if(unlikely(!group))return 0;
	flags=spinlock_lock_irqsave(&group->lock);
	ready=group->pending&mask&~blocked;
	spinlock_unlock_irqrestore(&group->lock,flags);
	return ready;
}

bool signal_group_has_unblocked(task_group*group,int sig){
	uint64_t blocked;
	uintn_t flags;
	bool found=false;
	list*node;
	signal_state*signals;
	if(unlikely(!group||sig<=0||sig>NSIG))return false;
	flags=spinlock_lock_irqsave(&group->lock);
	for(node=list_first(group->members.head);node;node=list_next(node)){
		container_val(m,node,task,group_node);
		task_state state=__atomic_load_n(&m->state,__ATOMIC_ACQUIRE);
		if(state==TASK_ZOMBIE||state==TASK_DEAD)continue;
		signals=m->signals;
		if(!signals)continue;
		blocked=spinlock_lock_irqsave(&signals->lock);
		if(!m->exiting)found=!(signals->blocked&sigmask(sig));
		spinlock_unlock_irqrestore(&signals->lock,blocked);
		if(found)break;
	}
	spinlock_unlock_irqrestore(&group->lock,flags);
	return found;
}

void signal_group_clear(task_group*group,uint64_t mask){
	uintn_t flags;
	if(unlikely(!group))return;
	flags=spinlock_lock_irqsave(&group->lock);
	group->pending&=~mask;
	spinlock_unlock_irqrestore(&group->lock,flags);
}

void signal_group_clear_stops(task_group*group){
	signal_group_clear(group,sigmask(SIGSTOP)|sigmask(SIGTSTP)|
		sigmask(SIGTTIN)|sigmask(SIGTTOU));
}

struct task*signal_group_pick(task_group*group,int sig){
	struct task*candidate=NULL;
	uint64_t blocked;
	uintn_t flags;
	list*node;
	task_state state;
	signal_state*signals;
	if(unlikely(!group||sig<=0||sig>NSIG))return NULL;
	flags=spinlock_lock_irqsave(&group->lock);
	for(node=list_first(group->members.head);node;node=list_next(node)){
		container_val(m,node,task,group_node);
		state=__atomic_load_n(&m->state,__ATOMIC_ACQUIRE);
		if(state==TASK_ZOMBIE||state==TASK_DEAD)continue;
		if(sig!=SIGKILL&&state==TASK_STOPPED)continue;
		signals=m->signals;
		if(!signals)continue;
		blocked=spinlock_lock_irqsave(&signals->lock);
		if(m->exiting||signals->blocked&sigmask(sig)){
			spinlock_unlock_irqrestore(&signals->lock,blocked);
			continue;
		}
		spinlock_unlock_irqrestore(&signals->lock,blocked);
		/*
		 * The group lock keeps task_destroy() out of task_group_leave(), so
		 * m remains valid while its signal state is inspected. Take the
		 * reference only after the mask check: task_put() must never run
		 * while this lock is held, because its final drop can re-enter
		 * task_group_leave() on the same lock.
		 */
		if(!task_get(m))continue;
		candidate=m;
		break;
	}
	spinlock_unlock_irqrestore(&group->lock,flags);
	return candidate;
}

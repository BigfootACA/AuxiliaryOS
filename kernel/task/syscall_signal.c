/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Signal system calls
 *
 */

// esr.h before context.h: it is what gives cpu_context its decoded esr view
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#if defined(__arm__)||defined(__aarch64__)
#include<reference/esr.h>
#endif
#include<context.h>
#include"task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "syscall: "
#include<stdio.h>
#include<platform.h>
// sections.h has to come first, initdata.h only defines INITDATA with it
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/signal.h>
#include"signal/signal-group.h"
#include<kernel/ns/pid.h>

extern intn_t signal_sys_rt_sigreturn(void);
extern intn_t signal_sys_sigaltstack(uintn_t input,uintn_t output);

#if __SIZEOF_POINTER__==4
struct user_sigaction{
	uint32_t handler;
	uint32_t flags;
	uint32_t restorer;
	uint32_t mask[2];
};
static_assert(sizeof(struct user_sigaction)==20,"ARM sigaction ABI size mismatch");
#elif __SIZEOF_POINTER__==8
struct user_sigaction{
	uint64_t handler;
	uint64_t flags;
	uint64_t restorer;
	uint64_t mask;
};
static_assert(sizeof(struct user_sigaction)==32,"AArch64 sigaction ABI size mismatch");
#else
#error unsupported sigaction pointer size
#endif

static void sigaction_from_user(
	struct k_sigaction*dst,const struct user_sigaction*src
){
	dst->handler=src->handler;
	dst->flags=src->flags;
	dst->restorer=src->restorer;
	#if __SIZEOF_POINTER__==4
	dst->mask=(uint64_t)src->mask[0]|((uint64_t)src->mask[1]<<32);
	#else
	dst->mask=src->mask;
	#endif
}

static void sigaction_to_user(
	struct user_sigaction*dst,const struct k_sigaction*src
){
	dst->handler=(uintn_t)src->handler;
	dst->flags=(uintn_t)src->flags;
	dst->restorer=(uintn_t)src->restorer;
	#if __SIZEOF_POINTER__==4
	dst->mask[0]=(uint32_t)src->mask;
	dst->mask[1]=(uint32_t)(src->mask>>32);
	#else
	dst->mask=src->mask;
	#endif
}

static mm_struct*syscall_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

static task*find_task_ns(pid_namespace*ns,uint32_t nr,bool thread){
	if(!nr)return NULL;
	if(ns&&ns->level>0)return task_find_ns_get(ns,nr,thread);
	return task_find_get((pid_t)nr);
}

/*
 * Every one of these takes a sigsetsize argument and every one of them must
 * check it. A libc built for a different word size would otherwise read or
 * write the wrong number of bytes through the pointer.
 */
static bool sigsetsize_ok(uintn_t size){
	return size==sizeof(uint64_t);
}

static intn_t sys_rt_sigaction(uintn_t sig,uintn_t act,uintn_t old,uintn_t size,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	signal_state*s;
	signal_handlers*h;
	struct k_sigaction in,out;
	struct user_sigaction user_in,user_out;
	task*t=task_current();
	(void)a4;(void)a5;
	if(!sigsetsize_ok(size))return -EINVAL;
	if((intn_t)sig<=0||sig>NSIG)return -EINVAL;
	// these two exist precisely so that a process cannot opt out of them
	if(sig==SIGKILL||sig==SIGSTOP)return -EINVAL;
	if(!t||!(s=t->signals))return -EPERM;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(act){
		if(mm_copy_from_user(mm,&user_in,act,sizeof(user_in))!=0)return -EFAULT;
		sigaction_from_user(&in,&user_in);
	}
	if(unlikely(!(h=signal_state_handlers_get(s))))return -EPERM;
	spinlock_lock(&h->lock);
	out=h->action[sig-1];
	if(act){
		h->action[sig-1]=in;
		// SIGKILL and SIGSTOP are already excluded above
		h->action[sig-1].mask&=
			~(sigmask(SIGKILL)|sigmask(SIGSTOP));
	}
	spinlock_unlock(&h->lock);
	signal_state_handlers_put(h);
	if(act&&(in.handler==SIG_IGN||
	(in.handler==SIG_DFL&&signal_default_is_ignore((int)sig)))){
		uintn_t irq_flags=spinlock_lock_irqsave(&s->lock);
		s->pending&=~sigmask(sig);
		spinlock_unlock_irqrestore(&s->lock,irq_flags);
		signal_group_clear(t->group,sigmask(sig));
	}
	if(old){
		sigaction_to_user(&user_out,&out);
		if(mm_copy_to_user(mm,old,&user_out,sizeof(user_out))!=0)return -EFAULT;
	}
	return 0;
}

static intn_t sys_rt_sigprocmask(uintn_t how,uintn_t set,uintn_t old,uintn_t size,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	signal_state*s;
	uint64_t in=0,out;
	task*t=task_current();
	(void)a4;(void)a5;
	if(!sigsetsize_ok(size))return -EINVAL;
	if(!t||!(s=t->signals))return -EPERM;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(set&&mm_copy_from_user(mm,&in,set,sizeof(in))!=0)return -EFAULT;
	uintn_t irq_flags=spinlock_lock_irqsave(&s->lock);
	out=s->blocked;
	if(set)switch(how){
		case SIG_BLOCK:s->blocked|=in;break;
		case SIG_UNBLOCK:s->blocked&=~in;break;
		case SIG_SETMASK:s->blocked=in;break;
		default:
			spinlock_unlock_irqrestore(&s->lock,irq_flags);
			return -EINVAL;
	}
	// blocking either of these is silently ignored, as it is on Linux
	s->blocked&=~(sigmask(SIGKILL)|sigmask(SIGSTOP));
	spinlock_unlock_irqrestore(&s->lock,irq_flags);
	if(old&&mm_copy_to_user(mm,old,&out,sizeof(out))!=0)return -EFAULT;
	return 0;
}

static intn_t sys_rt_sigpending(uintn_t set,uintn_t size,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	signal_state*s;
	uint64_t blocked,local,out;
	task*t=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!sigsetsize_ok(size))return -EINVAL;
	if(!t||!(s=t->signals))return -EPERM;
	if(!(mm=syscall_mm()))return -EFAULT;
	uintn_t irq_flags=spinlock_lock_irqsave(&s->lock);
	/*
	* Only the blocked ones. Anything unblocked would have been delivered
	* on the way out of the kernel and so is never observable here.
	*/
	blocked=s->blocked;
	local=s->pending;
	spinlock_unlock_irqrestore(&s->lock,irq_flags);
	out=(local|signal_group_pending_mask(t->group,~0ULL,0))&blocked;
	if(set&&mm_copy_to_user(mm,set,&out,sizeof(out))!=0)return -EFAULT;
	return 0;
}

/*
 * Replace the blocked mask and wait for a signal. Restoration is deferred to
 * the return-to-userspace path so the signal that woke us is selected with the
 * temporary mask while its handler frame records the original mask.
 */
static intn_t sys_rt_sigsuspend(uintn_t set,uintn_t size,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	signal_state*s;
	uint64_t in=0,saved;
	task*t=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!sigsetsize_ok(size))return -EINVAL;
	if(!t||!(s=t->signals))return -EPERM;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(mm_copy_from_user(mm,&in,set,sizeof(in))!=0)return -EFAULT;
	uintn_t irq_flags=spinlock_lock_irqsave(&s->lock);
	saved=s->blocked;
	s->blocked=in&~(sigmask(SIGKILL)|sigmask(SIGSTOP));
	spinlock_unlock_irqrestore(&s->lock,irq_flags);
	// an interruptible sleep with no deadline, woken by signal_send, until a signal that does something
	while(!signal_pending_effective(t))task_sleep_interruptible();
	signal_defer_mask_restore(t,saved);
	// always, even though a signal did arrive: that is what POSIX says
	return -EINTR;
}

static intn_t sys_kill(uintn_t pid,uintn_t sig,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	task*target;
	pid_namespace*ns;
	// as pid_t, as Linux reads it: a wider value is cut down first, then its sign looked at
	pid_t who=(pid_t)pid;
	(void)a2;(void)a3;(void)a4;(void)a5;
	task*cur=task_current();
	if((intn_t)sig<0||sig>NSIG)return -EINVAL;
	if(who==0){
		pid_t pgrp;
		if(!cur)return -ESRCH;
		pgrp=cur->ns_pgid?(pid_t)cur->ns_pgid:cur->pgid;
		return -signal_kill_many(pgrp,(int)sig,cur);
	}
	// -1 is everyone but init and the caller, the way shutdown ends what is left
	if(who<0){
		// no process group has the most negative id's opposite
		if(who==INT32_MIN)return -ESRCH;
		return -signal_kill_many(who==-1?0:-who,(int)sig,cur);
	}
	ns=pid_ns_active_get(cur);
	target=find_task_ns(ns,(uint32_t)who,false);
	pid_ns_put(ns);
	if(!target)
		return -ESRCH;
	// signal 0 is the existence check, and must post nothing
	if((r=signal_check_permission(cur,target,(int)sig))){}
	else if(sig==0)r=0;
	else r=signal_send_process(target,(int)sig,SI_USER,0);
	task_put(target);
	return r==0?0:-r;
}

static intn_t sys_tkill(uintn_t pid,uintn_t sig,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	task*target;
	pid_namespace*ns;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((intn_t)sig<0||sig>NSIG)return -EINVAL;
	ns=pid_ns_active_get(task_current());
	target=find_task_ns(ns,(uint32_t)pid,true);
	pid_ns_put(ns);
	if(!target)
		return -ESRCH;
	if((r=signal_check_permission(task_current(),target,(int)sig))){}
	else if(sig==0)r=0;
	else r=signal_send(target,(int)sig,SI_USER,0);
	task_put(target);
	return r==0?0:-r;
}

static intn_t sys_tgkill(uintn_t tgid,uintn_t pid,uintn_t sig,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	task*target;
	pid_namespace*ns;
	(void)a3;(void)a4;(void)a5;
	if((intn_t)tgid<=0||(intn_t)pid<=0||(intn_t)sig<0||sig>NSIG)
		return -EINVAL;
	ns=pid_ns_active_get(task_current());
	target=find_task_ns(ns,(uint32_t)pid,true);
	if(!target){
		pid_ns_put(ns);
		return -ESRCH;
	}
	if(task_tgid_nr(target,ns)!=(uint32_t)tgid)r=ESRCH;
	else if((r=signal_check_permission(task_current(),target,(int)sig))){}
	else if(sig==0)r=0;
	else r=signal_send(target,(int)sig,SI_USER,0);
	pid_ns_put(ns);
	task_put(target);
	return r==0?0:-r;
}

static intn_t sys_rt_sigreturn(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	return signal_sys_rt_sigreturn();
}

static intn_t sys_sigaltstack(uintn_t input,uintn_t output,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a2;(void)a3;(void)a4;(void)a5;
	return signal_sys_sigaltstack(input,output);
}

/*
 * nanosleep, which exists here mostly because it is the simplest thing a
 * signal can interrupt. A short sleep is rounded up to a millisecond rather
 * than becoming a busy return.
 */
struct user_timespec{
	int64_t tv_sec;
	int64_t tv_nsec;
};

static intn_t sys_nanosleep(uintn_t req,uintn_t rem,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	mm_struct*mm;
	struct user_timespec ts,left;
	uint64_t ms,start,now;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=syscall_mm()))return -EFAULT;
	if(mm_copy_from_user(mm,&ts,req,sizeof(ts))!=0)return -EFAULT;
	if(ts.tv_sec<0||ts.tv_nsec<0||ts.tv_nsec>=1000000000L)return -EINVAL;
	ms=timer_timespec_ms(ts.tv_sec,ts.tv_nsec);
	if(ms==0)return 0;
	start=timer_read_milliseconds();
	r=task_msleep_interruptible(ms);
	if(r==0)return 0;
	// interrupted: report what is left so the caller can resume the sleep
	if(rem){
		now=timer_read_milliseconds();
		uint64_t done=now>start?now-start:0;
		uint64_t back=ms>done?ms-done:0;
		memzero(&left,sizeof(left));
		left.tv_sec=(int64_t)(back/1000);
		left.tv_nsec=(int64_t)((back%1000)*1000000);
		if(mm_copy_to_user(mm,rem,&left,sizeof(left))!=0)return -EFAULT;
	}
	return -EINTR;
}

REGISTER_SYSCALL(kill,SYS_kill,"kill",sys_kill);
REGISTER_SYSCALL(tkill,SYS_tkill,"tkill",sys_tkill);
REGISTER_SYSCALL(tgkill,SYS_tgkill,"tgkill",sys_tgkill);
REGISTER_SYSCALL(rt_sigaction,SYS_rt_sigaction,"rt_sigaction",sys_rt_sigaction);
REGISTER_SYSCALL(rt_sigprocmask,SYS_rt_sigprocmask,"rt_sigprocmask",sys_rt_sigprocmask);
REGISTER_SYSCALL(rt_sigpending,SYS_rt_sigpending,"rt_sigpending",sys_rt_sigpending);
REGISTER_SYSCALL(rt_sigsuspend,SYS_rt_sigsuspend,"rt_sigsuspend",sys_rt_sigsuspend);
REGISTER_SYSCALL(rt_sigreturn,SYS_rt_sigreturn,"rt_sigreturn",sys_rt_sigreturn);
REGISTER_SYSCALL(sigaltstack,SYS_sigaltstack,"sigaltstack",sys_sigaltstack);
REGISTER_SYSCALL(nanosleep,SYS_nanosleep,"nanosleep",sys_nanosleep);

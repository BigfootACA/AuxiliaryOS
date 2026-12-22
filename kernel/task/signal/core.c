/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Signal state, posting and default actions
 *
 * Delivery into a user handler lives in the same file, further down; this
 * half is what a signal is before anyone catches it.
 *
 */

#include"signal-private.h"
#include"signal-group.h"
#ifdef CONFIG_SCHED_SELFTEST
#include"signal-lock-test.h"
#endif
#include<kernel/security/security.h>
#include<kernel/ns/pid.h>
#include<kernel/ns/capable.h>
#include<kernel/task/perm.h>

static spinlock signal_handlers_ref_lock=spinlock_initiator;

#ifdef CONFIG_SCHED_SELFTEST
signal_state*signal_state_handlers_test_fail_state;
#endif
#ifdef CONFIG_SCHED_SELFTEST
static spinlock signal_lock_test_lock=spinlock_initiator;
static signal_lock_test_hook signal_lock_test;
static void*signal_lock_test_context;
static unsigned signal_lock_test_active;

void signal_lock_test_set_hook(signal_lock_test_hook hook,void*context){
	uintn_t flags;
	for(;;){
		flags=spinlock_lock_irqsave(&signal_lock_test_lock);
		if(!signal_lock_test_active){
			signal_lock_test=hook;
			signal_lock_test_context=context;
			spinlock_unlock_irqrestore(&signal_lock_test_lock,flags);
			return;
		}
		spinlock_unlock_irqrestore(&signal_lock_test_lock,flags);
		cpu_relax();
	}
}

void signal_lock_test_notify(task*t,signal_state*s){
	signal_lock_test_hook hook;
	void*context;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&signal_lock_test_lock);
	hook=signal_lock_test;
	context=signal_lock_test_context;
	if(hook)signal_lock_test_active++;
	spinlock_unlock_irqrestore(&signal_lock_test_lock,flags);
	if(!hook)return;
	hook(t,s,context);
	flags=spinlock_lock_irqsave(&signal_lock_test_lock);
	signal_lock_test_active--;
	spinlock_unlock_irqrestore(&signal_lock_test_lock,flags);
}
#else
static void signal_lock_test_notify(task*t,signal_state*s){
	(void)t;
	(void)s;
}
#endif

static bool signal_is_stop(int sig){
	return sig==SIGSTOP||sig==SIGTSTP||sig==SIGTTIN||sig==SIGTTOU;
}

static void signal_clear_stops(signal_state*s){
	uintn_t flags;
	if(unlikely(!s))return;
	flags=spinlock_lock_irqsave(&s->lock);
	s->pending&=~(sigmask(SIGSTOP)|sigmask(SIGTSTP)|
		sigmask(SIGTTIN)|sigmask(SIGTTOU));
	spinlock_unlock_irqrestore(&s->lock,flags);
}

static signal_handlers*signal_handlers_new(void){
	signal_handlers*h;
	if(unlikely(!(h=zalloc(sizeof(*h)))))return NULL;
	h->lock=(spinlock)spinlock_initiator;
	h->refs=1;
	return h;
}

static void signal_handlers_unref(signal_handlers*h){
	bool release=false;
	if(unlikely(!h))return;
	spinlock_lock(&signal_handlers_ref_lock);
	if(likely(h->refs>0))release=--h->refs==0;
	spinlock_unlock(&signal_handlers_ref_lock);
	if(release)free(h);
}

signal_handlers*signal_state_handlers_get(signal_state*s){
	signal_handlers*h;
	if(unlikely(!s))return NULL;
	spinlock_lock(&signal_handlers_ref_lock);
	h=s->handlers;
	if(likely(h&&h->refs>0))h->refs++;
	else h=NULL;
	spinlock_unlock(&signal_handlers_ref_lock);
	return h;
}

void signal_state_handlers_put(signal_handlers*h){
	signal_handlers_unref(h);
}

static bool signal_handlers_current(signal_state*s,signal_handlers*h){
	bool current;
	spinlock_lock(&signal_handlers_ref_lock);
	current=s->handlers==h;
	spinlock_unlock(&signal_handlers_ref_lock);
	return current;
}

/*
 * Every signalfd reader and poller, whichever task's signals it reads: one
 * queue that lives for good, so no poll entry outlives what it waits on.
 * Signals are few, and each woken reader looks at its own task.
 */
wait_queue signal_readers=wait_queue_initiator("signalfd");
spinlock signal_readers_lock=spinlock_initiator;

signal_state*signal_state_new(void){
	signal_state*s;
	if(unlikely(!(s=zalloc(sizeof(signal_state)))))EPRET(ENOMEM);
	s->lock=(spinlock)spinlock_initiator;
	s->alt_flags=SS_DISABLE;
	if(unlikely(!(s->handlers=signal_handlers_new()))){
		free(s);
		EPRET(ENOMEM);
	}
	// every action starts at SIG_DFL, which zalloc already gave us
	return s;
}

/*
 * fork inherits the handlers and the blocked mask but not the pending set:
 * a signal sent to the parent was sent to the parent.
 */
signal_state*signal_state_clone(signal_state*src){
	signal_state*s;
	signal_handlers*h;
	if(unlikely(!src))return signal_state_new();
	if(unlikely(!(s=signal_state_new())))return NULL;
	if(unlikely(!(h=signal_state_handlers_get(src)))){
		signal_state_free(s);
		EPRET(ESRCH);
	}
	spinlock_lock(&h->lock);
	memcpy(s->handlers->action,h->action,sizeof(s->handlers->action));
	spinlock_unlock(&h->lock);
	signal_state_handlers_put(h);
	uintn_t flags=spinlock_lock_irqsave(&src->lock);
	s->blocked=src->blocked;
	s->alt_sp=src->alt_sp;
	s->alt_size=src->alt_size;
	s->alt_flags=src->alt_flags;
	spinlock_unlock_irqrestore(&src->lock,flags);
	return s;
}

signal_state*signal_state_share_handlers(signal_state*src){
	signal_state*s;
	signal_handlers*h;
	uintn_t flags;
	if(unlikely(!src))return signal_state_new();
	if(unlikely(!(s=signal_state_new())))return NULL;
	if(unlikely(!(h=signal_state_handlers_get(src)))){
		signal_state_free(s);
		EPRET(ESRCH);
	}
	signal_handlers_unref(s->handlers);
	s->handlers=h;
	flags=spinlock_lock_irqsave(&src->lock);
	s->blocked=src->blocked;
	spinlock_unlock_irqrestore(&src->lock,flags);
	return s;
}

int signal_state_handlers_prepare(signal_state*s,signal_handlers**out){
	if(unlikely(!s||!out))RET(EINVAL);
	*out=NULL;
#ifdef CONFIG_SCHED_SELFTEST
	if(unlikely(__atomic_load_n(&signal_state_handlers_test_fail_state,__ATOMIC_ACQUIRE)==s&&
		__atomic_exchange_n(&signal_state_handlers_test_fail_state,NULL,__ATOMIC_ACQ_REL)==s))
		return ENOMEM;
#endif
	if(unlikely(!(*out=signal_handlers_new())))return ENOMEM;
	return 0;
}

void signal_state_handlers_install(signal_state*s,signal_handlers*prepared){
	signal_handlers*old;
	if(unlikely(!s||!prepared))return;
	old=s->handlers;
	spinlock_lock(&old->lock);
	memcpy(prepared->action,old->action,sizeof(prepared->action));
	spinlock_lock(&signal_handlers_ref_lock);
	s->handlers=prepared;
	spinlock_unlock(&signal_handlers_ref_lock);
	spinlock_unlock(&old->lock);
	signal_handlers_unref(old);
}

void signal_state_handlers_discard(signal_handlers*prepared){
	signal_handlers_unref(prepared);
}

void signal_state_free(signal_state*s){
	if(unlikely(!s))return;
	signal_handlers_unref(s->handlers);
	free(s);
}

void signal_state_exec(signal_state*s){
	signal_handlers*h;
	int i;
	if(unlikely(!s))return;
	if(unlikely(!(h=signal_state_handlers_get(s))))return;
	s->alt_sp=s->alt_size=0;
	s->alt_flags=SS_DISABLE;
	spinlock_lock(&h->lock);
	/*
	* exec replaces caught dispositions with SIG_DFL, but it does not
	* discard pending signals (or the siginfo which belongs to them).  In
	* particular, a SIGKILL posted while this task is entering the new image
	* must still be delivered after exec completes.
	*/
	for(i=0;i<NSIG;i++){
		if(h->action[i].handler==SIG_IGN)continue;
		memzero(&h->action[i],sizeof(h->action[i]));
	}
	spinlock_unlock(&h->lock);
	signal_state_handlers_put(h);
}

/*
 * What happens to a signal nobody installed a handler for. Only two outcomes
 * are implemented: ignore it, or terminate the process. Stop and continue
 * would need job control, which needs a session and a controlling terminal,
 * and neither exists.
 */
bool signal_default_is_ignore(int sig){
	switch(sig){
		case SIGCHLD:
		case SIGURG:
		case SIGWINCH:
		case SIGCONT:
			return true;
		default:
			return false;
	}
}

bool signal_default_is_fatal(int sig){
	if(sig<=0||sig>NSIG)return false;
	return !signal_default_is_ignore(sig);
}

bool signal_init_forced(int sig,int code){
	if(code==SI_KERNEL)return sig==SIGKILL;
	// the codes of a fault, raised in the task that faulted
	return code>SI_USER&&code<SI_KERNEL;
}

bool signal_pending(task*t){
	uint64_t blocked,ready;
	signal_state*s;
	uintn_t flags;
	if(unlikely(!t||!(s=t->signals)))return false;
	flags=spinlock_lock_irqsave(&s->lock);
	blocked=s->blocked;
	ready=(s->pending&~blocked);
	spinlock_unlock_irqrestore(&s->lock,flags);
	if(ready)return true;
	return signal_group_pending_mask(t->group,~0ULL,blocked)!=0;
}

bool signal_pending_fatal(task*t){
	signal_state*s=t?t->signals:NULL;
	uint64_t blocked,pending;
	uintn_t flags;
	if(!s)return false;
	flags=spinlock_lock_irqsave(&s->lock);
	blocked=s->blocked;
	pending=s->pending&~blocked;
	spinlock_unlock_irqrestore(&s->lock,flags);
	pending|=signal_group_pending_mask(t->group,~0ULL,blocked);
	return (pending&sigmask(SIGKILL))!=0;
}

bool signal_pending_effective(task*t){
	signal_state*s;
	signal_handlers*h;
	uint64_t blocked,ready,ignored=0;
	uintn_t flags;
	if(unlikely(!t||!(s=t->signals)))return false;
	flags=spinlock_lock_irqsave(&s->lock);
	blocked=s->blocked;
	ready=s->pending&~blocked;
	spinlock_unlock_irqrestore(&s->lock,flags);
	ready|=signal_group_pending_mask(t->group,~0ULL,blocked);
	if(!ready)return false;
	if(unlikely(!(h=signal_state_handlers_get(s))))return false;
	spinlock_lock(&h->lock);
	for(int sig=1;sig<=NSIG;sig++){
		uint64_t handler=h->action[sig-1].handler;
		if((ready&sigmask(sig))&&(handler==SIG_IGN||(handler==SIG_DFL&&signal_default_is_ignore(sig))))
			ignored|=sigmask(sig);
	}
	spinlock_unlock(&h->lock);
	signal_state_handlers_put(h);
	if(ignored){
		// dropped as delivery would drop them, unless blocked again meanwhile
		flags=spinlock_lock_irqsave(&s->lock);
		s->pending&=~(ignored&~s->blocked);
		spinlock_unlock_irqrestore(&s->lock,flags);
		signal_group_clear(t->group,ignored&~blocked);
	}
	return (ready&~ignored)!=0;
}

void signal_defer_mask_restore(task*t,uint64_t saved){
	signal_state*s=t?t->signals:NULL;
	uintn_t flags;
	if(unlikely(!s))return;
	flags=spinlock_lock_irqsave(&s->lock);
	s->saved_blocked=saved;
	s->restore_blocked=true;
	spinlock_unlock_irqrestore(&s->lock,flags);
}

void signal_restore_deferred_mask(task*t){
	signal_state*s=t?t->signals:NULL;
	uintn_t flags;
	if(unlikely(!s))return;
	flags=spinlock_lock_irqsave(&s->lock);
	if(s->restore_blocked){
		s->blocked=s->saved_blocked;
		s->saved_blocked=0;
		s->restore_blocked=false;
	}
	spinlock_unlock_irqrestore(&s->lock,flags);
}

/*
 * Wake a task that is sleeping interruptibly so it can notice the signal.
 * task_wake() cannot be used: it treats TASK_SLEEP and TASK_UNINTERRUPT
 * identically, and an uninterruptible sleep is exactly the one that must be
 * left alone.
 */
static void signal_wake_up(task*t,bool stopped){
	bool woken=false;
	sched_lock_acquire();
	if(t->state==TASK_SLEEP||(stopped&&t->state==TASK_STOPPED)){
		wait_queue_remove_task_locked(t);
		// clears wake_at and puts it back on the run queue
		sched_enqueue_wake_locked(t);
		woken=true;
	}
	sched_lock_release();
	if(woken)sched_notify();
}

static void signal_info_fill(
	struct k_siginfo*info,int sig,int code,uint64_t addr,bool sender_info
){
	memzero(info,sizeof(*info));
	info->si_signo=sig;
	info->si_code=code;
	if(code==SI_USER&&sender_info){
		task*cur=task_current();
		info->kill.si_pid=cur?(int32_t)cur->pid:0;
		info->kill.si_uid=cur?cur->uid:0;
	}else info->fault.si_addr=addr;
}

static int signal_send_common(task*t,int sig,int code,uint64_t addr,bool sender_info);

int signal_send(task*t,int sig,int code,uint64_t addr){
	return signal_send_common(t,sig,code,addr,true);
}

int signal_send_noinfo(task*t,int sig){
	return signal_send_common(t,sig,SI_USER,0,false);
}

static int signal_send_common(task*t,int sig,int code,uint64_t addr,bool sender_info){
	signal_state*s;
	signal_handlers*h;
	uint64_t disposition;
	uintn_t flags;
	bool wake=false;
	if(unlikely(sig<=0||sig>NSIG))RET(EINVAL);
	if(unlikely(!t))RET(ESRCH);
	sched_lock_acquire();
	if(unlikely(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||t->exiting)){
		sched_lock_release();
		RET(ESRCH);
	}
	s=t->signals;
	sched_lock_release();
	if(unlikely(!s))RET(EPERM);
	if(sig==SIGCONT){
		signal_clear_stops(s);
		task_continue(t);
	}else if(signal_is_stop(sig)){
		flags=spinlock_lock_irqsave(&s->lock);
		s->pending&=~sigmask(SIGCONT);
		spinlock_unlock_irqrestore(&s->lock,flags);
		task_cancel_continue(t);
	}
	if(t->tgid==1&&!signal_init_forced(sig,code)&&(sig==SIGKILL||sig==SIGSTOP))return 0;
	for(;;){
		if(unlikely(!(h=signal_state_handlers_get(s))))RET(ESRCH);
		spinlock_lock(&h->lock);
		if(likely(signal_handlers_current(s,h)))break;
		spinlock_unlock(&h->lock);
		signal_state_handlers_put(h);
	}
	if(sig==SIGKILL||sig==SIGSTOP){
		h->action[sig-1].handler=SIG_DFL;
	}
	disposition=h->action[sig-1].handler;
	spinlock_unlock(&h->lock);
	signal_state_handlers_put(h);
	flags=spinlock_lock_irqsave(&s->lock);
	signal_lock_test_notify(t,s);
	if(unlikely(t->exiting)){
		spinlock_unlock_irqrestore(&s->lock,flags);
		return ESRCH;
	}
	if(sig==SIGKILL||sig==SIGSTOP)s->blocked&=~sigmask(sig);
	if(t->tgid==1&&!signal_init_forced(sig,code)&&disposition==SIG_DFL&&!(s->blocked&sigmask(sig))){
		spinlock_unlock_irqrestore(&s->lock,flags);
		return 0;
	}
	if((disposition==SIG_IGN||(disposition==SIG_DFL&&signal_default_is_ignore(sig)))&&!(s->blocked&sigmask(sig))){
		s->pending&=~sigmask(sig);
		spinlock_unlock_irqrestore(&s->lock,flags);
		return 0;
	}
	signal_info_fill(&s->info[sig-1],sig,code,addr,sender_info);
	s->pending|=sigmask(sig);
	wake=(s->pending&~s->blocked)!=0;
	spinlock_unlock_irqrestore(&s->lock,flags);
	spinlock_lock(&signal_readers_lock);
	wait_queue_wake_all(&signal_readers);
	spinlock_unlock(&signal_readers_lock);
	if(wake)signal_wake_up(t,sig==SIGKILL);
	return 0;
}

int signal_send_process(task*t,int sig,int code,uint64_t addr){
	struct k_siginfo info;
	signal_handlers*handlers;
	task_group*group;
	signal_state*s;
	task*candidate;
	uint64_t disposition;
	uintn_t flags;
	if(unlikely(!t))RET(ESRCH);
	if(unlikely(sig<=0||sig>NSIG))RET(EINVAL);
	if(unlikely(!(s=t->signals)))RET(EPERM);
	if(unlikely(!(group=t->group)))RET(ESRCH);
	handlers=s->handlers;
	if(sig==SIGCONT){
		signal_group_clear_stops(group);
		signal_clear_stops(s);
		task_continue(t);
	}else if(signal_is_stop(sig)){
		signal_group_clear(group,sigmask(SIGCONT));
		flags=spinlock_lock_irqsave(&s->lock);
		s->pending&=~sigmask(SIGCONT);
		spinlock_unlock_irqrestore(&s->lock,flags);
		task_cancel_continue(t);
	}
	if(t->tgid==1&&!signal_init_forced(sig,code)&&(sig==SIGKILL||sig==SIGSTOP))return 0;
	spinlock_lock(&handlers->lock);
	if(sig==SIGKILL||sig==SIGSTOP)handlers->action[sig-1].handler=SIG_DFL;
	disposition=handlers->action[sig-1].handler;
	spinlock_unlock(&handlers->lock);
	if(t->tgid==1&&!signal_init_forced(sig,code)&&
		disposition==SIG_DFL&&signal_group_has_unblocked(group,sig))return 0;
	if((disposition==SIG_IGN||
		(disposition==SIG_DFL&&signal_default_is_ignore(sig)))&&
		signal_group_has_unblocked(group,sig)){
		signal_group_clear(group,sigmask(sig));
		return 0;
	}
	signal_info_fill(&info,sig,code,addr,true);
	signal_group_queue(group,sig,&info);
	candidate=signal_group_pick(group,sig);
	if(candidate){
		signal_wake_up(candidate,sig==SIGKILL);
		task_put(candidate);
	}
	spinlock_lock(&signal_readers_lock);
	wait_queue_wake_all(&signal_readers);
	spinlock_unlock(&signal_readers_lock);
	return 0;
}

int signal_send_pgrp(int pgid,int sig){
	pid_t pids[128];
	size_t n=0,i;
	list*l;
	int sent=0,last=ESRCH;
	if(unlikely(pgid<=0||sig<0||sig>NSIG))RET(EINVAL);
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->pgid!=pgid||t->state==TASK_ZOMBIE||t->state==TASK_DEAD)continue;
		if(n<sizeof(pids)/sizeof(pids[0]))pids[n++]=t->pid;
	}while((l=list_next(l)));
	sched_lock_release();
	for(i=0;i<n;i++){
		task*t=task_find_get(pids[i]);
		int r;
		if(!t)continue;
		if(sig==0)r=0;
		else r=signal_send(t,sig,SI_USER,0);
		task_put(t);
		if(r==0)sent++;
		else last=r;
	}
	return sent?0:last;
}

static bool signal_dac_allows(const task*sender,const task*t,int sig){
	if(!sender)return true;
	if(sender->euid==t->uid||sender->euid==t->suid||sender->uid==t->uid||sender->uid==t->suid)return true;
	// a session's processes may always wake each other
	return sig==SIGCONT&&sender->sid==t->sid;
}

bool signal_may_send(const task*sender,const task*t,int sig){
	if(!sender)return true;
	if(sender->aux_role!=AUX_ROLE_MANAGER&&
		!task_app_reaches(t,sender->aux_app,sender->aux_role,sender->aux_role_unit))return false;
	if(task_capable(sender,NS_CAP_KILL))return true;
	return signal_dac_allows(sender,t,sig);
}

int signal_check_permission(const task*sender,const task*t,int sig){
	if(!t)return ESRCH;
	if(!signal_may_send(sender,t,sig))return EPERM;
	return security_task_kill(sender,t,sig);
}

bool signal_may_send_cred(const perm_cred*sender,const task*t,int sig){
	if(!t)return false;
	if(!sender)return true;
	if(sender->role!=AUX_ROLE_MANAGER&&
		!task_app_reaches(t,sender->app,sender->role,sender->role_unit))return false;
	if(!sender->uid)return true;
	if(sender->uid==t->uid||sender->uid==t->suid||
		sender->ruid==t->uid||sender->ruid==t->suid)return true;
	return sig==SIGCONT&&sender->sid==t->sid;
}

int signal_kill_many(pid_t pgid,int sig,task*sender,bool global){
	size_t n=0,cap=0,i;
	pid_t*pids=NULL;
	int sent=0,denied=0;
	pid_namespace*ns=NULL;
	pid_t anchor=0;
	list*l;
	if(unlikely(sig<0||sig>NSIG))RET(EINVAL);
	if(sender)ns=pid_ns_active_get(sender);
	if(pgid>0){
		if(global||!ns||ns->level==0)anchor=pgid;
		else{
			size_t ncand=0,ccand=0,j;
			pid_t*candidates=NULL;
			for(;;){
				size_t want=0;
				sched_lock_acquire();
				if((l=list_first(sched_tasks)))do{
					container_val(t,l,task,all);
					if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||
					   !t->signals||t->pgid<=0)continue;
					if(t->ns_pgid!=(uint32_t)pgid)continue;
					if(!task_tgid_nr(t,ns))continue;
					if(want<ccand)candidates[want]=t->pid;
					want++;
				}while((l=list_next(l)));
				sched_lock_release();
				if(want<=ccand){ncand=want;break;}
				free(candidates);
				ccand=want+16;
				if(!(candidates=malloc(ccand*sizeof(*candidates)))){
					pid_ns_put(ns);
					RET(ENOMEM);
				}
			}
			for(j=0;j<ncand&&!anchor;j++){
				pid_namespace*tns;
				task*t;
				t=task_find_get(candidates[j]);
				if(!t)continue;
				if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||
				   !t->signals||t->pgid<=0||
				   t->ns_pgid!=(uint32_t)pgid||!task_tgid_nr(t,ns)){
					task_put(t);
					continue;
				}
				tns=pid_ns_active_get(t);
				if(tns==ns)anchor=t->pgid;
				pid_ns_put(tns);
				task_put(t);
			}
			free(candidates);
			if(!anchor){
				pid_ns_put(ns);
				RET(ESRCH);
			}
		}
	}
	// count, then collect into room for that many, which may since have grown
	for(;;){
		size_t want=0;
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||!t->signals)continue;
			if(pgid>0){
				if(t->pgid!=anchor)continue;
				if(ns&&!task_tgid_nr(t,ns))continue;
			}else{
				if(sender&&t->tgid==sender->tgid)continue;
				if(ns){
					uint32_t nr=task_tgid_nr(t,ns);
					if(!nr||nr<=1)continue;
				}else if(t->tgid==1)continue;
			}
			if(want<cap)pids[want]=t->pid;
			want++;
		}while((l=list_next(l)));
		sched_lock_release();
		if(want<=cap){
			n=want;
			break;
		}
		free(pids);
		cap=want+16;
		if(!(pids=malloc(cap*sizeof(*pids)))){
			pid_ns_put(ns);
			RET(ENOMEM);
		}
	}
	for(i=0;i<n;i++){
		task*t=task_find_get(pids[i]);
		if(!t)continue;
		int error=signal_check_permission(sender,t,sig);
		if(error)denied=error;
		else if(!sig||!signal_send(t,sig,SI_USER,0))sent++;
		task_put(t);
	}
	pid_ns_put(ns);
	free(pids);
	return sent?0:denied?:ESRCH;
}

int signal_raise(int sig,int code,uint64_t addr){
	return signal_send(task_current(),sig,code,addr);
}

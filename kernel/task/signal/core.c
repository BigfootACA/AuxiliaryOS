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
#if CONFIG_SCHED_SELFTEST
#include"signal-lock-test.h"
#endif

static spinlock signal_handlers_ref_lock=spinlock_initiator;

#ifdef CONFIG_SCHED_SELFTEST
signal_state*signal_state_handlers_test_fail_state;
#endif
#if CONFIG_SCHED_SELFTEST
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
	bool ret;
	signal_state*s;
	uintn_t flags;
	if(unlikely(!t||!(s=t->signals)))return false;
	flags=spinlock_lock_irqsave(&s->lock);
	ret=(s->pending&~s->blocked)!=0;
	spinlock_unlock_irqrestore(&s->lock,flags);
	return ret;
}

bool signal_pending_fatal(task*t){
	signal_state*s=t?t->signals:NULL;
	uint64_t pending;
	uintn_t flags;
	if(!s)return false;
	flags=spinlock_lock_irqsave(&s->lock);
	pending=s->pending&~s->blocked;
	spinlock_unlock_irqrestore(&s->lock,flags);
	return (pending&sigmask(SIGKILL))!=0;
}

bool signal_pending_effective(task*t){
	signal_state*s;
	signal_handlers*h;
	uint64_t ready,ignored=0;
	uintn_t flags;
	if(unlikely(!t||!(s=t->signals)))return false;
	flags=spinlock_lock_irqsave(&s->lock);
	ready=s->pending&~s->blocked;
	spinlock_unlock_irqrestore(&s->lock,flags);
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

static int signal_send_common(
	task*t,int sig,int code,uint64_t addr,bool process,bool sender_info
);

int signal_send(task*t,int sig,int code,uint64_t addr){
	return signal_send_common(t,sig,code,addr,false,true);
}

int signal_send_noinfo(task*t,int sig){
	return signal_send_common(t,sig,SI_USER,0,false,false);
}

static int signal_send_common(
	task*t,int sig,int code,uint64_t addr,bool process,bool sender_info
){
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
	/*
	* A kernel task has no signal state and no way to run a handler, so
	* there is nothing to post to. Reporting success would tell the caller
	* its signal will arrive when it never can.
	*/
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
	/*
	* SIGKILL and SIGSTOP can be neither blocked nor caught, so force
	* their action back to the default on the way in rather than checking
	* for them at every point that consults the table.
	*/
	/*
	 * Init cannot be stopped or killed but by the kernel itself: as on
	 * Linux, a signal sent to it is only kept when it has a handler for it
	 * or has it blocked, which is how it reads signals through a signalfd,
	 * whoever sent it, as a SIGPIPE the kernel raises. A fault of its own
	 * still kills it, as does the kernel's SIGKILL.
	 */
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
	if(process&&sig!=SIGKILL&&sig!=SIGSTOP&&(s->blocked&sigmask(sig))){
		spinlock_unlock_irqrestore(&s->lock,flags);
		return EAGAIN;
	}
	if(sig==SIGKILL||sig==SIGSTOP)s->blocked&=~sigmask(sig);
	if(t->tgid==1&&!signal_init_forced(sig,code)&&disposition==SIG_DFL&&!(s->blocked&sigmask(sig))){
		spinlock_unlock_irqrestore(&s->lock,flags);
		return 0;
	}
	/*
	* Ignored signals are discarded rather than left pending, unless they
	* are blocked: the handler may change before they are unblocked, and a
	* signalfd reads them blocked. In particular, the default-ignored
	* SIGCHLD must not interrupt a blocking syscall merely because a
	* waitable child changed state.
	*/
	if((disposition==SIG_IGN||(disposition==SIG_DFL&&signal_default_is_ignore(sig)))&&!(s->blocked&sigmask(sig))){
		s->pending&=~sigmask(sig);
		spinlock_unlock_irqrestore(&s->lock,flags);
		return 0;
	}
	/*
	* Standard signals are not queued. If one is already pending its
	* siginfo is replaced, which is what POSIX specifies outside the
	* realtime range.
	*/
	s->pending|=sigmask(sig);
	memzero(&s->info[sig-1],sizeof(s->info[sig-1]));
	s->info[sig-1].si_signo=sig;
	s->info[sig-1].si_code=code;
	if(code==SI_USER&&sender_info){
		task*cur=task_current();
		s->info[sig-1].kill.si_pid=cur?(int32_t)cur->pid:0;
		s->info[sig-1].kill.si_uid=cur?cur->uid:0;
	}else s->info[sig-1].fault.si_addr=addr;
	// only an unblocked signal is worth interrupting a sleep for
	wake=(s->pending&~s->blocked)!=0;
	spinlock_unlock_irqrestore(&s->lock,flags);
	// a blocked one is what a signalfd waits for, under the lock it waits with
	spinlock_lock(&signal_readers_lock);
	wait_queue_wake_all(&signal_readers);
	spinlock_unlock(&signal_readers_lock);
	/* SIGKILL must also release a task stopped by SIGSTOP. */
	if(wake)signal_wake_up(t,sig==SIGKILL);
	return 0;
}

static bool signal_process_thread_wants(task*t,int sig){
	signal_state*s;
	uintn_t flags;
	bool wants;
	if(unlikely(!t||t->state==TASK_ZOMBIE||t->state==TASK_DEAD||t->exiting))return false;
	if(sig==SIGKILL)return true;
	if(t->state==TASK_STOPPED)return false;
	if(unlikely(!(s=t->signals)))return false;
	flags=spinlock_lock_irqsave(&s->lock);
	wants=(s->blocked&sigmask(sig))==0;
	spinlock_unlock_irqrestore(&s->lock,flags);
	return wants;
}

int signal_send_process(task*t,int sig,int code,uint64_t addr){
	task*candidate=NULL;
	bool unavailable;
	bool eligible;
	bool force_fallback;
	list*l;
	int r;
	if(unlikely(!t))RET(ESRCH);
	if(unlikely(sig<=0||sig>NSIG))RET(EINVAL);
	/* SIGCONT resumes the suggested stopped thread before recipient choice. */
	if(sig==SIGCONT){
		signal_clear_stops(t->signals);
		task_continue(t);
	}
	for(unsigned attempt=0;attempt<64;attempt++){
		eligible=false;
		force_fallback=attempt==63;
		sched_lock_acquire();
		unavailable=t->state==TASK_ZOMBIE||t->state==TASK_DEAD||t->exiting;
		if(!force_fallback&&signal_process_thread_wants(t,sig)&&task_get(t)){
			candidate=t;
			eligible=true;
		}
		if(!force_fallback&&!candidate&&(l=list_first(sched_tasks)))do{
			container_val(c,l,task,all);
			if(c==t||c->tgid!=t->tgid)continue;
			if(!signal_process_thread_wants(c,sig))continue;
			if(!task_get(c))continue;
			candidate=c;
			eligible=true;
			break;
		}while((l=list_next(l)));
		/* A dead leader still needs a live home for the signal if all block it. */
		if(!candidate&&(unavailable||force_fallback)&&(l=list_first(sched_tasks)))do{
			container_val(c,l,task,all);
			if(c->tgid!=t->tgid||c->state==TASK_ZOMBIE||c->state==TASK_DEAD||c->exiting)continue;
			if(!c->signals||!task_get(c))continue;
			candidate=c;
			break;
		}while((l=list_next(l)));
		/* No thread wants it, but a live target keeps the pending signal local. */
		if(!candidate&&!unavailable&&task_get(t))candidate=t;
		sched_lock_release();
		if(!candidate)RET(ESRCH);
		r=signal_send_common(candidate,sig,code,addr,eligible,true);
		task_put(candidate);
		candidate=NULL;
		if(r!=ESRCH&&r!=EAGAIN)return r;
	}
	RET(ESRCH);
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

bool signal_may_send(const task*sender,const task*t,int sig){
	if(!sender||!sender->euid)return true;
	if(sender->euid==t->uid||sender->euid==t->suid||sender->uid==t->uid||sender->uid==t->suid)return true;
	// a session's processes may always wake each other
	return sig==SIGCONT&&sender->sid==t->sid;
}

int signal_kill_many(pid_t pgid,int sig,task*sender){
	size_t n=0,cap=0,i;
	pid_t*pids=NULL;
	int sent=0,denied=0;
	list*l;
	if(unlikely(sig<0||sig>NSIG))RET(EINVAL);
	// count, then collect into room for that many, which may since have grown
	for(;;){
		size_t want=0;
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||!t->signals)continue;
			if(pgid>0?t->pgid!=pgid:(t->tgid==1||(sender&&t->tgid==sender->tgid)))continue;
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
		if(!(pids=malloc(cap*sizeof(*pids))))RET(ENOMEM);
	}
	for(i=0;i<n;i++){
		task*t=task_find_get(pids[i]);
		if(!t)continue;
		if(!signal_may_send(sender,t,sig))denied++;
		else if(!sig||!signal_send(t,sig,SI_USER,0))sent++;
		task_put(t);
	}
	free(pids);
	return sent?0:denied?EPERM:ESRCH;
}

int signal_raise(int sig,int code,uint64_t addr){
	return signal_send(task_current(),sig,code,addr);
}

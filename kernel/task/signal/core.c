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

/* Interrupts off: the timer's wants sched_lock, whose holder may want this one. */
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
	uintn_t flags;
	if(unlikely(!h))return;
	flags=spinlock_lock_irqsave(&signal_handlers_ref_lock);
	if(likely(h->refs>0))release=--h->refs==0;
	spinlock_unlock_irqrestore(&signal_handlers_ref_lock,flags);
	if(release)free(h);
}

signal_handlers*signal_state_handlers_get(signal_state*s){
	signal_handlers*h;
	uintn_t flags;
	if(unlikely(!s))return NULL;
	flags=spinlock_lock_irqsave(&signal_handlers_ref_lock);
	h=s->handlers;
	if(likely(h&&h->refs>0))h->refs++;
	else h=NULL;
	spinlock_unlock_irqrestore(&signal_handlers_ref_lock,flags);
	return h;
}

void signal_state_handlers_put(signal_handlers*h){
	signal_handlers_unref(h);
}

void signal_action_set_locked(signal_handlers*h,int sig,const struct k_sigaction*action){
	h->action[sig-1]=*action;
	h->action[sig-1].mask&=~(sigmask(SIGKILL)|sigmask(SIGSTOP));
	if(sig==SIGCHLD)__atomic_add_fetch(&h->child_action_seq,1,__ATOMIC_RELEASE);
}

void signal_autoreap_ask(task*t,signal_autoreap*answer){
	signal_handlers*h=t?signal_state_handlers_get(t->signals):NULL;
	*answer=(signal_autoreap){.handlers=h};
	if(!h)return;
	spinlock_lock(&h->lock);
	const struct k_sigaction*action=&h->action[SIGCHLD-1];
	answer->reaped=action->handler==SIG_IGN||has_bit(action->flags,SA_NOCLDWAIT);
	answer->seq=__atomic_load_n(&h->child_action_seq,__ATOMIC_RELAXED);
	spinlock_unlock(&h->lock);
}

// the answer keeps its table, so exec cannot have put another one at the same address
bool signal_autoreap_holds(const task*t,const signal_autoreap*answer){
	signal_handlers*h=answer->handlers;
	if(!h)return true;
	return __atomic_load_n(&t->signals->handlers,__ATOMIC_ACQUIRE)==h&&
		__atomic_load_n(&h->child_action_seq,__ATOMIC_ACQUIRE)==answer->seq;
}

void signal_autoreap_done(signal_autoreap*answer){
	signal_state_handlers_put(answer->handlers);
	answer->handlers=NULL;
}

bool signal_child_stops_wanted(task*t){
	signal_handlers*h=t?signal_state_handlers_get(t->signals):NULL;
	bool wanted;
	if(!h)return false;
	spinlock_lock(&h->lock);
	const struct k_sigaction*action=&h->action[SIGCHLD-1];
	wanted=action->handler!=SIG_IGN&&!has_bit(action->flags,SA_NOCLDSTOP);
	spinlock_unlock(&h->lock);
	signal_state_handlers_put(h);
	return wanted;
}

static bool signal_handlers_current(signal_state*s,signal_handlers*h){
	bool current;
	uintn_t flags=spinlock_lock_irqsave(&signal_handlers_ref_lock);
	current=s->handlers==h;
	spinlock_unlock_irqrestore(&signal_handlers_ref_lock,flags);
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
	signal_handlers*h;
	if(unlikely(!(s=kvzalloc(sizeof(signal_state)))))EPRET(ENOMEM);
	s->lock=(spinlock)spinlock_initiator;
	s->alt_flags=SS_DISABLE;
	if(unlikely(!(h=signal_handlers_new()))){
		kvfree(s);
		EPRET(ENOMEM);
	}
	__atomic_store_n(&s->handlers,h,__ATOMIC_RELEASE);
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
	__atomic_store_n(&s->handlers,h,__ATOMIC_RELEASE);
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
	uintn_t flags;
	if(unlikely(!s||!prepared))return;
	old=__atomic_load_n(&s->handlers,__ATOMIC_ACQUIRE);
	spinlock_lock(&old->lock);
	memcpy(prepared->action,old->action,sizeof(prepared->action));
	flags=spinlock_lock_irqsave(&signal_handlers_ref_lock);
	__atomic_store_n(&s->handlers,prepared,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&signal_handlers_ref_lock,flags);
	spinlock_unlock(&old->lock);
	signal_handlers_unref(old);
}

void signal_state_handlers_discard(signal_handlers*prepared){
	signal_handlers_unref(prepared);
}

void signal_state_free(signal_state*s){
	if(unlikely(!s))return;
	signal_handlers_unref(s->handlers);
	kvfree(s);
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
	__atomic_add_fetch(&h->child_action_seq,1,__ATOMIC_RELEASE);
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

/*
 * signal_pending() for the running task on its way back to user mode, with
 * interrupts off. It takes no lock: nothing sleeps on the answer, and a
 * running task is sent no interrupt for a signal, so one posted while we look
 * is taken at the next trap, as it was with the lock. A sending that this task
 * has learnt of through any lock or release is seen, the loads being acquires
 * that follow it. Others change blocked only to unblock SIGKILL or SIGSTOP.
 * Whoever checks before sleeping needs signal_pending() and its locks.
 */
bool signal_pending_return(task*t){
	signal_state*s=t?t->signals:NULL;
	if(unlikely(!s))return false;
	uint64_t blocked=__atomic_load_n(&s->blocked,__ATOMIC_ACQUIRE);
	if(__atomic_load_n(&s->pending,__ATOMIC_ACQUIRE)&~blocked)return true;
	task_group*group=t->group;
	return group&&(__atomic_load_n(&group->pending,__ATOMIC_ACQUIRE)&~blocked);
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

bool signal_is_held(task*t,int sig){
	signal_state*s=t?t->signals:NULL;
	signal_handlers*h;
	uintn_t flags;
	bool held;
	if(!s)return true;
	flags=spinlock_lock_irqsave(&s->lock);
	held=(s->blocked&sigmask(sig))!=0;
	spinlock_unlock_irqrestore(&s->lock,flags);
	if(held||!(h=signal_state_handlers_get(s)))return true;
	spinlock_lock(&h->lock);
	held=h->action[sig-1].handler==SIG_IGN;
	spinlock_unlock(&h->lock);
	signal_state_handlers_put(h);
	return held;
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
	/* only the task itself sets the flag: without one there is nothing to lock for */
	if(unlikely(!s)||!s->restore_blocked)return;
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
	struct k_siginfo*info,int sig,int code,uint64_t addr,const task*sender
){
	memzero(info,sizeof(*info));
	info->si_signo=sig;
	info->si_code=code;
	if(code==SI_USER&&sender){
		info->kill.si_pid=(int32_t)sender->pid;
		info->kill.si_uid=sender->uid;
	}else info->fault.si_addr=addr;
}

static int signal_send_common(task*t,const struct k_siginfo*info,uint64_t walk);
static int signal_send_process_info(task*t,const struct k_siginfo*info);

int signal_send(task*t,int sig,int code,uint64_t addr){
	struct k_siginfo info;
	signal_info_fill(&info,sig,code,addr,task_current());
	return signal_send_common(t,&info,0);
}

int signal_send_noinfo(task*t,int sig){
	struct k_siginfo info;
	signal_info_fill(&info,sig,SI_USER,0,NULL);
	return signal_send_common(t,&info,0);
}

int signal_send_child(task*parent,task*child,int sig,int code,int status){
	struct k_siginfo info={.si_signo=sig,.si_code=code};
	int r;
	// by the numbers of parent, as one whose first thread ended has no namespaces left
	info.child.si_pid=(int32_t)task_tgid_nr_ns_common(child,parent->tgid_numbers[0].ns);
	info.child.si_uid=child->uid;
	info.child.si_status=status;
	// a parent whose first thread ended has it sent to the threads still running
	if((r=signal_send_common(parent,&info,0))==ESRCH)r=signal_send_process_info(parent,&info);
	return r;
}

#define SIGNAL_WALK_BATCH 32

/*
 * A walk of every live task that matches, however many there are and with no
 * memory to allocate. Tasks are in the order they were started in, so the
 * last one looked at is all there is to remember between two batches.
 *
 * It looks only at those there were as it began, and at those whose making
 * had begun by then, so no amount of forking makes it longer. A task it is
 * yet to reach that forks later sends itself the signal before it does, in
 * signal_fork_begin: its child has it from there, even if that task is gone
 * by the time the walk would have come to it.
 */
typedef struct signal_walk{
	// grows from one walk to the next
	uint64_t id;
	uint64_t last;
	int sig;
	// who sends it, and whether it goes only to those it may signal
	task*sender;
	bool check;
	// in this group, or with 0 in any
	pid_t pgid;
	// known in this namespace
	pid_namespace*ns;
	// neither init nor of the process except, for kill -1
	bool all;
	pid_t except;
	// under sched_lock: its place in signal_walks, and how it went with those that forked
	list node;
	bool sent;
	int denied;
}signal_walk;

// under sched_lock: the walks under way, oldest first, and the id of the last one begun
static list*signal_walks;
static uint64_t signal_walk_last=1;

static bool signal_walk_matches(const signal_walk*w,task*t){
	if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||!t->signals)return false;
	if(w->pgid&&t->pgid!=w->pgid)return false;
	if(w->all&&((w->except&&t->tgid==w->except)||t->tgid==1))return false;
	if(w->ns){
		uint32_t nr=task_tgid_nr(t,w->ns);
		if(!nr||(w->all&&nr==1))return false;
	}
	return true;
}

// whether t got the signal of w; one that may not be signalled is left as it was
static bool signal_walk_give(const signal_walk*w,task*t,int*denied){
	int error=w->check?signal_check_permission(w->sender,t,w->sig):0;
	struct k_siginfo info;
	if(error)*denied=error;
	signal_info_fill(&info,w->sig,SI_USER,0,w->sender);
	return !error&&(!w->sig||!signal_send_common(t,&info,w->id));
}

/*
 * A copy of the first walk after id and up to last that is yet to reach t,
 * with a reference to its sender. The walk itself may end once sched_lock is
 * released.
 */
static bool signal_walk_owed_locked(task*t,uint64_t id,uint64_t last,signal_walk*out){
	signal_state*s=t->signals;
	list*l;
	if((l=list_first(signal_walks)))do{
		container_val(w,l,signal_walk,node);
		uintn_t flags;
		bool had;
		if(w->id<=id||w->id>last||!signal_walk_matches(w,t))continue;
		flags=spinlock_lock_irqsave(&s->lock);
		had=s->group_walk[w->sig-1]>=w->id;
		spinlock_unlock_irqrestore(&s->lock,flags);
		if(had)continue;
		*out=*w;
		// it is in the middle of the walk, so it is there to be had
		if(out->sender)task_get(out->sender);
		return true;
	}while((l=list_next(l)));
	return false;
}

static void signal_walk_told_locked(uint64_t id,bool sent,int denied){
	list*l;
	if((l=list_first(signal_walks)))do{
		container_val(w,l,signal_walk,node);
		if(w->id!=id)continue;
		if(sent)w->sent=true;
		if(denied)w->denied=denied;
		return;
	}while((l=list_next(l)));
}

// what a signal to a group does to a fork of s's under way, s->lock held
static void signal_group_note_locked(signal_state*s,int sig,uint64_t walk){
	s->group_walk[sig-1]=MAX(s->group_walk[sig-1],walk);
	if(!s->forking)return;
	if(sig==SIGCONT)s->fork_pending&=~(sigmask(SIGSTOP)|sigmask(SIGTSTP)|
		sigmask(SIGTTIN)|sigmask(SIGTTOU));
	else if(signal_is_stop(sig))s->fork_pending&=~sigmask(SIGCONT);
}

void signal_fork_begin(task*parent,task*child,bool process){
	signal_state*s=parent->signals;
	signal_walk walk={0};
	uintn_t flags;
	sched_lock_acquire();
	// a walk begun from here on looks at the child itself
	child->made_walk=signal_walk_last;
	while(likely(s)&&signal_walk_owed_locked(parent,walk.id,child->made_walk,&walk)){
		int denied=0;
		bool sent;
		sched_lock_release();
		sent=signal_walk_give(&walk,parent,&denied);
		if(walk.sender)task_put(walk.sender);
		sched_lock_acquire();
		signal_walk_told_locked(walk.id,sent,denied);
	}
	sched_lock_release();
	if(!process||unlikely(!s))return;
	flags=spinlock_lock_irqsave(&s->lock);
	s->forking=true;
	/*
	 * One parent is yet to notice may end it as soon as the fork is done,
	 * and would leave the child behind. One it has blocked can be from long
	 * ago, and stays its own.
	 */
	s->fork_pending=s->pending&s->group_sent&~s->blocked;
	spinlock_unlock_irqrestore(&s->lock,flags);
}

void signal_fork_commit_locked(task*parent,task*child){
	signal_state*s=parent?parent->signals:NULL,*c=child->signals;
	uintn_t flags;
	if(!child->made_walk)child->made_walk=signal_walk_last;
	if(!s||unlikely(!c))return;
	// no one else can have found the child yet
	flags=spinlock_lock_irqsave(&s->lock);
	c->pending|=s->fork_pending;
	c->group_sent|=s->fork_pending;
	for(int i=0;i<NSIG;i++)if(s->fork_pending&sigmask(i+1))c->info[i]=s->info[i];
	memcpy(c->group_walk,s->group_walk,sizeof(c->group_walk));
	s->fork_pending=0;
	s->forking=false;
	spinlock_unlock_irqrestore(&s->lock,flags);
}

void signal_fork_cancel(task*parent){
	signal_state*s=parent->signals;
	uintn_t flags;
	if(unlikely(!s))return;
	flags=spinlock_lock_irqsave(&s->lock);
	s->fork_pending=0;
	s->forking=false;
	spinlock_unlock_irqrestore(&s->lock,flags);
}

static int signal_send_common(task*t,const struct k_siginfo*info,uint64_t walk){
	int sig=info->si_signo,code=info->si_code;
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
	if(walk){
		bool had;
		flags=spinlock_lock_irqsave(&s->lock);
		had=s->group_walk[sig-1]>=walk;
		spinlock_unlock_irqrestore(&s->lock,flags);
		// by way of the fork that made it, or merged with one sent since
		if(had)return 0;
	}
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
	if(walk){
		// the walk and t itself, forking, may both have come this far
		if(s->group_walk[sig-1]>=walk){
			spinlock_unlock_irqrestore(&s->lock,flags);
			return 0;
		}
		signal_group_note_locked(s,sig,walk);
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
	s->info[sig-1]=*info;
	if(walk){
		s->group_sent|=sigmask(sig);
		if(s->forking)s->fork_pending|=sigmask(sig);
	}else if(!(s->pending&sigmask(sig)))s->group_sent&=~sigmask(sig);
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
	signal_info_fill(&info,sig,code,addr,task_current());
	return signal_send_process_info(t,&info);
}

static int signal_send_process_info(task*t,const struct k_siginfo*info){
	int sig=info->si_signo,code=info->si_code;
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
	// t may be in execve, which replaces the table and drops the old one
	for(;;){
		if(unlikely(!(handlers=signal_state_handlers_get(s))))RET(ESRCH);
		spinlock_lock(&handlers->lock);
		if(likely(signal_handlers_current(s,handlers)))break;
		spinlock_unlock(&handlers->lock);
		signal_state_handlers_put(handlers);
	}
	if(sig==SIGKILL||sig==SIGSTOP)handlers->action[sig-1].handler=SIG_DFL;
	disposition=handlers->action[sig-1].handler;
	spinlock_unlock(&handlers->lock);
	signal_state_handlers_put(handlers);
	if(t->tgid==1&&!signal_init_forced(sig,code)&&
		disposition==SIG_DFL&&signal_group_has_unblocked(group,sig))return 0;
	if((disposition==SIG_IGN||
		(disposition==SIG_DFL&&signal_default_is_ignore(sig)))&&
		signal_group_has_unblocked(group,sig)){
		signal_group_clear(group,sigmask(sig));
		return 0;
	}
	signal_group_queue(group,sig,info);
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

// the next tasks of a walk, each with a reference, 0 at its end
static size_t signal_walk_next(signal_walk*w,task*tasks[SIGNAL_WALK_BATCH]){
	size_t n=0;
	list*l;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->start_seq<=w->last||t->made_walk>=w->id)continue;
		if(!signal_walk_matches(w,t)||!task_get(t))continue;
		w->last=t->start_seq;
		tasks[n++]=t;
	}while(n<SIGNAL_WALK_BATCH&&(l=list_next(l)));
	sched_lock_release();
	return n;
}

// 0 when one got it
static int signal_walk_send(signal_walk*w){
	task*tasks[SIGNAL_WALK_BATCH];
	bool sent=false;
	int denied=0;
	size_t n;
	sched_lock_acquire();
	w->id=++signal_walk_last;
	// signal 0 only asks whether there is one, and is nothing to a child
	if(w->sig)list_obj_add(&signal_walks,&w->node);
	sched_lock_release();
	while((w->sig||!sent)&&(n=signal_walk_next(w,tasks))){
		for(size_t i=0;i<n;i++){
			if(signal_walk_give(w,tasks[i],&denied))sent=true;
			task_put(tasks[i]);
		}
	}
	sched_lock_acquire();
	if(w->sig)list_obj_strip(&signal_walks,&w->node);
	sched_lock_release();
	if(w->sent)sent=true;
	return sent?0:denied?:w->denied?:ESRCH;
}

int signal_send_pgrp(int pgid,int sig){
	signal_walk walk={.pgid=pgid,.sig=sig,.sender=task_current()};
	if(unlikely(pgid<=0||sig<0||sig>NSIG))RET(EINVAL);
	return signal_walk_send(&walk);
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

// the group that the processes of ns itself know by this number, 0 when there is none
static pid_t signal_ns_group(pid_namespace*ns,uint32_t nr){
	pid_t pgid=0;
	list*l;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||!t->signals)continue;
		// its numbers start with the one in its own namespace
		if(t->ns_pgid==nr&&t->pgid>0&&t->tgid_numbers[0].ns==&ns->ns)pgid=t->pgid;
	}while(!pgid&&(l=list_next(l)));
	sched_lock_release();
	return pgid;
}

int signal_kill_many(pid_t pgid,int sig,task*sender,bool global){
	pid_namespace*ns=NULL;
	signal_walk walk={.sig=sig,.sender=sender,.check=true};
	int r;
	if(unlikely(sig<0||sig>NSIG))RET(EINVAL);
	if(sender)ns=pid_ns_active_get(sender);
	walk.ns=ns;
	if(pgid<=0){
		walk.all=true;
		walk.except=sender?sender->tgid:0;
	}else if(global||!ns||ns->level==0)walk.pgid=pgid;
	else if(!(walk.pgid=signal_ns_group(ns,(uint32_t)pgid))){
		pid_ns_put(ns);
		RET(ESRCH);
	}
	r=signal_walk_send(&walk);
	pid_ns_put(ns);
	return r;
}

int signal_raise(int sig,int code,uint64_t addr){
	return signal_send(task_current(),sig,code,addr);
}

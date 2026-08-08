/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Task scheduler
 *
 * A priority aware round robin scheduler over a single global run queue.
 * Switching is currently cooperative: a task gives the cpu up by calling
 * schedule(), task_yield(), task_block() or task_msleep(), or by exiting.
 * sched_tick() already maintains time slices and sets need_resched, so
 * wiring it into a timer interrupt is all that is needed to become
 * preemptive.
 *
 * Locking: sched_lock protects the run queue, the global task list, every
 * task state field and every wait queue. It is never held across
 * arch_task_switch().
 *
 */

#include"task.h"
#include<kernel/irq.h>
#include<kernel/perf.h>
#include<kernel/tty.h>
#include<kernel/clockevent.h>
#include<platform.h>

spinlock sched_lock=spinlock_initiator;
list*sched_tasks=NULL;

/*
 * Runnable tasks, one FIFO queue per priority level, linked through
 * task.node. The bitmap has one bit per queue, so finding the highest
 * priority with anything in it is a count-trailing-zeros rather than a walk
 * of every runnable task. Both enqueue and pick are O(1).
 *
 * Priority 0 is the highest, so the lowest set bit is the one to serve, and
 * that is exactly what __builtin_ctzll gives.
 */
#define SCHED_PRIORITY_COUNT (TASK_PRIORITY_IDLE+1)
#define SCHED_WAKE_SGI 1U
static_assert(
	SCHED_PRIORITY_COUNT<=64,
	"the run queue bitmap is one word, so priorities must fit in it"
);
static list_queue sched_ready[SCHED_PRIORITY_COUNT];
static uint64_t sched_ready_map=0;
static size_t sched_ready_count=0;
static size_t sched_idle_count=0;
static uint64_t sched_idle_mask=0;
static bool sched_idle_dispatching=false;
static bool sched_ipi_ready=false;

// a priority that cannot index the array would corrupt whatever is next to it
static unsigned sched_priority_of(task*t){
	int p=t->priority;
	if(unlikely(p<0))p=0;
	if(unlikely(p>=(int)SCHED_PRIORITY_COUNT))p=SCHED_PRIORITY_COUNT-1;
	return (unsigned)p;
}

// deadline ordered sleepers, independently linked from run and wait queues
static list_queue sched_timed=list_queue_initiator;
static size_t sched_timed_count=0;
static uint64_t sched_next_wake=0;

// number of tasks that have exited and not been released yet
static size_t sched_zombie_count=0;
static bool sched_reap_running=false;

/*
 * This is also the secondary-cpu startup gate.  Publish it with release
 * semantics only after every boot-time service used by scheduled tasks is
 * ready; secondary_main() observes it with acquire semantics before entering
 * the idle loop.
 */
static bool sched_enabled=false;

/*
 * Per cpu scheduler state. cpu->index is a small dense index into
 * cpus_virt_map, which has exactly this many slots.
 */
#define SCHED_MAX_CPUS (PAGE_SIZE/sizeof(void*))

typedef struct sched_cpu{
	// immutable owner, also carried across the assembly switch as its cookie
	cpu*owner;
	// the task that runs when this cpu has nothing else to do
	task*idle;
	// task we switched away from, requeued by sched_post_switch
	task*prev;
	// task whose context is being restored; published on the new stack
	task*next;
	// true between publishing a switch and completing it on the new stack
	bool switching;
	uint64_t ticks;
	// local interrupt state saved while this cpu owns sched_lock
	uintn_t lock_irq_flags;
}sched_cpu;

static sched_cpu sched_cpus[SCHED_MAX_CPUS];
static uintn_t sched_boot_irq_flags;

// wake every timed sleeper whose deadline has passed, cheap when there are none
static void sched_wake_expired(void);

// release tasks that have exited and left their stack behind
static void sched_reap(void);

static sched_cpu*cpu_sched(cpu*c){
	if(unlikely(!c))return NULL;
	if(unlikely(c->index>=SCHED_MAX_CPUS))return NULL;
	return &sched_cpus[c->index];
}

static uintn_t sched_context_sp(const task*t){
	return t?arch_task_context_sp(&t->ctx):0;
}

static void sched_check_context(const task*t){
	uintn_t lo,hi,sp;
	if(unlikely(!t||!t->stack||t->stack_len==0))return;
	lo=(uintn_t)t->stack;
	hi=lo+t->stack_len;
	sp=sched_context_sp(t);
	PANIC_IF(
		hi<lo||sp<lo||sp>hi||(sp&((sizeof(uintn_t)==8)?15:7)),
		"task %"FMT_64" (%s) has context SP 0x%"FMT_HN
		" outside stack [0x%"FMT_HN",0x%"FMT_HN"]",
		t->pid,t->name?:"(unnamed)",sp,lo,hi
	);
}

void sched_lock_acquire(void){
	sched_cpu*sc=cpu_sched(cpu_get_current());
	uintn_t flags=irq_save();
	if(sc)sc->lock_irq_flags=flags;
	else sched_boot_irq_flags=flags;
	spinlock_lock(&sched_lock);
}

void sched_lock_release(void){
	sched_cpu*sc=cpu_sched(cpu_get_current());
	uintn_t flags=sc?sc->lock_irq_flags:sched_boot_irq_flags;
	spinlock_unlock(&sched_lock);
	irq_restore(flags);
}

task*task_current(void){
	cpu*c=cpu_get_current();
	return likely(c)?c->task:NULL;
}

bool sched_is_enabled(void){
	return __atomic_load_n(&sched_enabled,__ATOMIC_ACQUIRE);
}

size_t sched_runnable_count(void){
	return __atomic_load_n(&sched_ready_count,__ATOMIC_ACQUIRE);
}

void sched_notify(void){
	uint64_t bit,mask;
	if(__atomic_load_n(&sched_idle_count,__ATOMIC_ACQUIRE)==0)return;
	if(__atomic_load_n(&sched_ipi_ready,__ATOMIC_ACQUIRE))for(;;){
		mask=__atomic_load_n(&sched_idle_mask,__ATOMIC_ACQUIRE);
		/* Every addressable idle CPU already has a wakeup pending. */
		if(!mask)return;
		bit=ULL(1)<<__builtin_ctzll(mask);
		if(!__atomic_compare_exchange_n(
			&sched_idle_mask,&mask,mask&~bit,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
		))continue;
		if(irq_send_ipi(SCHED_WAKE_SGI,bit)==0)return;
		__atomic_fetch_or(&sched_idle_mask,bit,__ATOMIC_RELEASE);
		break;
	}
	/* Controllers without scheduler IPIs retain the broadcast WFE path. */
	cpu_send();
}

static bool sched_wake_ipi(unsigned irq,void*arg){
	(void)irq,(void)arg;
	return true;
}

static void sched_timed_publish_locked(void){
	uint64_t next=0;
	if(sched_timed.head){
		task*t=container_of(sched_timed.head,task,timer_node);
		next=t->wake_at;
	}
	__atomic_store_n(&sched_timed_count,sched_timed.count,__ATOMIC_RELEASE);
	__atomic_store_n(&sched_next_wake,next,__ATOMIC_RELEASE);
}

static void sched_timed_remove_locked(task*t){
	if(unlikely(!t)||!t->timed_queued)return;
	list_queue_remove(&sched_timed,&t->timer_node);
	t->timed_queued=false;
	sched_timed_publish_locked();
}

void sched_enqueue_locked(task*t){
	if(unlikely(!t))return;
	// the idle task is never queued, it is only used as a fallback
	if(unlikely(t->is_idle))return;
	if(unlikely(t->state==TASK_ZOMBIE||t->state==TASK_DEAD))return;
	sched_timed_remove_locked(t);
	t->wake_at=0;
	/* A reclaimer owns the address space; remember the wake for its release. */
	if(unlikely(t->mm_reclaiming)){
		t->reclaim_wake_pending=true;
		return;
	}
	/*
	 * A task may be woken just before the cpu that put it to sleep switches
	 * away. Make the operation idempotent instead of linking the same node a
	 * second time. A wait-queue link is removed before making the task ready.
	 */
	if(t->queue_kind==TASK_QUEUE_READY){
		t->state=TASK_READY;
		return;
	}
	if(t->queue_kind==TASK_QUEUE_WAIT){
		if(t->waiting)list_queue_remove(&t->waiting->waiters,&t->node);
		t->waiting=NULL;
		t->queue_kind=TASK_QUEUE_NONE;
	}
	PANIC_IF(
		t->node.prev||t->node.next,
		"task %"FMT_64" (%s) has a stale queue link",
		t->pid,t->name?:"(unnamed)"
	);
	t->waiting=NULL;
	/*
	 * oncpu is deliberately left alone. It says "this task's registers are
	 * still live on a cpu", and only sched_post_switch() knows when that
	 * stops being true. Clearing it here would make a task queued by
	 * task_wake() immediately pickable while the cpu it is leaving is
	 * still running on its stack.
	 */
	t->state=TASK_READY;
	/*
	 * Remember which queue it went into. Priority can be changed while a
	 * task is queued, and the only way to take it out again is to know
	 * where it was put.
	 */
	t->queued_priority=sched_priority_of(t);
	list_queue_push(&sched_ready[t->queued_priority],&t->node);
	t->queue_kind=TASK_QUEUE_READY;
	sched_ready_map|=BIT(t->queued_priority);
	__atomic_add_fetch(&sched_ready_count,1,__ATOMIC_RELEASE);
}

static void sched_unlink_ready_locked(task*t){
	unsigned p;
	if(unlikely(!t||t->queue_kind!=TASK_QUEUE_READY))return;
	p=t->queued_priority;
	PANIC_IF(
		p>=SCHED_PRIORITY_COUNT||
		(!t->node.prev&&!t->node.next&&sched_ready[p].head!=&t->node),
		"task %"FMT_64" (%s) is marked ready but is not linked",
		t->pid,t->name?:"(unnamed)"
	);
	list_queue_remove(&sched_ready[p],&t->node);
	if(list_queue_empty(&sched_ready[p]))sched_ready_map&=~BIT(p);
	if(likely(__atomic_load_n(&sched_ready_count,__ATOMIC_RELAXED)>0))
		__atomic_sub_fetch(&sched_ready_count,1,__ATOMIC_RELEASE);
	t->queue_kind=TASK_QUEUE_NONE;
}

void sched_dequeue_locked(task*t){
	if(unlikely(!t||t->state!=TASK_READY))return;
	sched_unlink_ready_locked(t);
}

void sched_timed_add_locked(task*t){
	list*at;
	if(unlikely(!t||!t->wake_at))return;
	sched_timed_remove_locked(t);
	for(at=sched_timed.head;at;at=at->next){
		task*queued=container_of(at,task,timer_node);
		if(t->wake_at<queued->wake_at)break;
	}
	if(!at)list_queue_push(&sched_timed,&t->timer_node);
	else{
		t->timer_node.prev=at->prev;
		t->timer_node.next=at;
		if(at->prev)at->prev->next=&t->timer_node;
		else sched_timed.head=&t->timer_node;
		at->prev=&t->timer_node;
		sched_timed.count++;
	}
	t->timed_queued=true;
	sched_timed_publish_locked();
}

/*
 * Take the highest priority runnable task off the run queue and mark it
 * running so that no other cpu can claim it. sched_lock must be held.
 *
 * The bitmap says which priorities have anything in them, so the highest one
 * is a count-trailing-zeros away rather than a walk of the whole run queue.
 */
static task*sched_pick_locked(void){
	uint64_t map=sched_ready_map;
	while(map){
		unsigned p=(unsigned)__builtin_ctzll(map);
		list*l=sched_ready[p].head;
		while(l){
			list*n=list_next(l);
			container_val(t,l,task,node);
			/*
			 * A task that was woken between task_block() and the
			 * switch away from it is back on the run queue while
			 * its registers are still live on the cpu it is
			 * leaving. Resuming it here would run two cpus on one
			 * stack. Leave it queued until that cpu publishes that
			 * it is done by clearing oncpu.
			 */
			if(likely(
				t->state==TASK_READY&&
				t->queue_kind==TASK_QUEUE_READY&&
				!t->oncpu
			)){
				list_queue_remove(&sched_ready[p],&t->node);
				if(list_queue_empty(&sched_ready[p]))
					sched_ready_map&=~BIT(p);
				if(likely(__atomic_load_n(
					&sched_ready_count,__ATOMIC_RELAXED
				)>0))__atomic_sub_fetch(
					&sched_ready_count,1,__ATOMIC_RELEASE
				);
				t->queue_kind=TASK_QUEUE_NONE;
				t->state=TASK_RUNNING;
				return t;
			}
			l=n;
		}
		// nothing usable at this priority, try the next one down
		map&=~BIT(p);
	}
	return NULL;
}

static void sched_check_stack(task*t){
	uint64_t got;
	if(unlikely(!t||!t->stack))return;
	if(likely(*(uint64_t*)t->stack==TASK_STACK_MAGIC))return;
	got=*(uint64_t*)t->stack;
	/*
	 * The value matters as much as the fact. Zero means something memset
	 * over the stack, which is what handing the same memory out twice
	 * looks like; anything else is a stray write or a genuine overflow.
	 */
	panic(
		"kernel stack of task %"FMT_64" (%s) at %p overflowed: "
		"guard is 0x%"FMT_H64" not 0x%"FMT_H64", state %s, %"FMT_S" bytes",
		t->pid,t->name?:"(unnamed)",t->stack,
		got,(uint64_t)TASK_STACK_MAGIC,
		task_state_to_str(t->state,"?"),t->stack_len
	);
}

void sched_post_switch(void*cookie){
	cpu*c;
	sched_cpu*sc=cookie;
	task*prev,*next;
	bool zombie;
	uintn_t incoming_irq_flags;
	PANIC_IF(!sc||!(c=sc->owner),"scheduler switch has no CPU owner");
	next=sc->next;
	prev=sc->prev;
	PANIC_IF(
		!sc->switching||!prev||!next,
		"CPU %"FMT_UN" completed an invalid scheduler switch",c->index
	);
	PANIC_IF(next->oncpu!=c,
		"incoming task %"FMT_64" lost CPU %"FMT_UN,
		next->pid,c->index);
	/* This is the first task publication performed on the new stack. */
	c->task=next;
	perf_task_sched_in(next);
	sc->next=NULL;
	sched_check_context(prev);
	incoming_irq_flags=arch_task_irq_flags(&next->ctx);
	sc->prev=NULL;
	sched_lock_acquire();
	/*
	 * A task that only lost the cpu is still runnable and goes back on
	 * the run queue. Anything that blocked, exited or was already
	 * requeued by a concurrent task_wake stays where it is.
	 */
	if(prev->state==TASK_RUNNING&&!prev->is_idle)
		sched_enqueue_locked(prev);
	zombie=prev->state==TASK_ZOMBIE;
	/*
	 * The incoming task owns the CPU now, so joiners can be woken here. Keep
	 * the oncpu publication under sched_lock with the reaper/joiner checks;
	 * once this function unlocks, prev is no longer touched.
	 */
	if(zombie)wait_queue_wake_all_locked(&prev->exited);
	mem_barrier();
	prev->oncpu=NULL;
	mem_barrier();
	sc->switching=false;
	sched_lock_release();
	/* A queued task can become pickable only after its old CPU clears oncpu. */
	if(__atomic_load_n(&sched_ready_count,__ATOMIC_ACQUIRE)>0)sched_notify();
	irq_restore(incoming_irq_flags);
}

void schedule(void){
	cpu*c;
	sched_cpu*sc;
	task*prev,*next;
	bool idle_dispatch=false;
	uintn_t switch_irq_flags;
	if(unlikely(!sched_is_enabled()))return;
	/*
	 * These have to run on every pass through the scheduler, not only from
	 * the idle loop. schedule() returns early below when nothing else is
	 * runnable, so a task that just loops on task_yield() would otherwise
	 * keep the idle task off the cpu forever and no timed sleeper would
	 * ever be woken. Both calls are gated on a counter, so they cost
	 * nothing when there is nothing to do.
	 */
	sched_wake_expired();
	sched_reap();
	/* The common idle-tick and single-runnable-task paths need no global
	 * serialization. Runnable publication uses release ordering. */
	prev=task_current();
	if(__atomic_load_n(&sched_ready_count,__ATOMIC_ACQUIRE)==0&&prev&&
	   prev->state==TASK_RUNNING){
		prev->slice=TASK_SLICE_DEFAULT;
		prev->need_resched=false;
		return;
	}
	/*
	 * Reaping releases address spaces and emits diagnostics. Under memory
	 * pressure either operation can sleep and resume this task on another CPU,
	 * so no per-CPU pointer may survive across the housekeeping calls above.
	 */
	switch_irq_flags=irq_save();
	if(unlikely(!(sc=cpu_sched((c=cpu_get_current()))))){
		irq_restore(switch_irq_flags);
		return;
	}
	if(unlikely(!sc->idle)){
		irq_restore(switch_irq_flags);
		return;
	}
	PANIC_IF(sc->owner!=c,"CPU %"FMT_UN" has another scheduler owner",c->index);
	PANIC_IF(sc->switching,"nested scheduler switch on CPU %"FMT_UN,c->index);
	prev=c->task?:sc->idle;
	PANIC_IF(prev->oncpu!=c,
		"CPU %"FMT_UN" task %"FMT_64" is owned by %p",
		c->index,prev->pid,prev->oncpu);
	/* A broadcast event may wake dozens of idle CPUs. Let one of them wait
	 * for the run-queue lock while the rest return to WFE. */
	if(prev->is_idle&&!__atomic_load_n(&sched_ipi_ready,__ATOMIC_ACQUIRE)){
		if(__atomic_exchange_n(
			&sched_idle_dispatching,true,__ATOMIC_ACQ_REL
		)){
			irq_restore(switch_irq_flags);
			return;
		}
		idle_dispatch=true;
	}
	/* Keep this CPU identity stable until arch_task_switch changes stacks. */
	sc->lock_irq_flags=switch_irq_flags;
	spinlock_lock(&sched_lock);
	next=sched_pick_locked();
	if(!next){
		// nothing else wants the cpu
		if(prev->state==TASK_RUNNING){
			if(idle_dispatch)__atomic_store_n(
				&sched_idle_dispatching,false,__ATOMIC_RELEASE
			);
			sched_lock_release();
			prev->slice=TASK_SLICE_DEFAULT;
			prev->need_resched=false;
			return;
		}
		// prev gave the cpu up for good, fall back to the idle task
		next=sc->idle;
		next->state=TASK_RUNNING;
	}
	/*
	 * sched_pick_locked can hand prev back when another cpu woke it
	 * between task_block() and here. Switching to ourselves is a no-op.
	 */
	if(unlikely(next==prev)){
		if(idle_dispatch)__atomic_store_n(
			&sched_idle_dispatching,false,__ATOMIC_RELEASE
		);
		sched_lock_release();
		prev->state=TASK_RUNNING;
		prev->slice=TASK_SLICE_DEFAULT;
		prev->need_resched=false;
		return;
	}
	PANIC_IF(next->oncpu&&next->oncpu!=c,
		"task %"FMT_64" is owned by another CPU",next->pid);
	next->oncpu=c;
	next->slice=TASK_SLICE_DEFAULT;
	next->need_resched=false;
	next->switches++;
	sc->prev=prev;
	sc->next=next;
	sc->switching=true;
	/* IRQs stay masked until arch_task_switch saves prev's real state. */
	spinlock_unlock(&sched_lock);
	if(idle_dispatch)__atomic_store_n(
		&sched_idle_dispatching,false,__ATOMIC_RELEASE
	);
	sched_check_stack(prev);
	perf_task_sched_out(prev);
	/*
	 * Install the incoming task's address space before its first
	 * instruction runs. A kernel task has none, so TTBR0 is emptied rather
	 * than left pointing at whatever user process ran last.
	 */
	if(next->mm!=prev->mm){
		if(next->mm)mm_activate(next->mm);
		else mm_deactivate();
	}
	sched_check_context(next);
	arch_task_switch(&prev->ctx,&next->ctx,switch_irq_flags,sc);
}

void sched_tick(void){
	task*t;
	sched_cpu*sc;
	if(unlikely(!sched_is_enabled()))return;
	if(unlikely(!(sc=cpu_sched(cpu_get_current()))))return;
	sc->ticks++;
	if(unlikely(!(t=task_current())))return;
	if(t->slice>0)t->slice--;
	if(t->slice==0)t->need_resched=true;
}

int task_start(task*t){
	pid_t pid;
	int priority;
	char name[64];
	if(unlikely(!t))RET(EINVAL);
	if(unlikely(!t->stack||!t->entrypoint))RET(EINVAL);
	sched_lock_acquire();
	if(unlikely(
		t->state!=TASK_NEW||t->queue_kind!=TASK_QUEUE_NONE||
		t->node.prev||t->node.next||t->all.prev||t->all.next
	)){
		sched_lock_release();
		RET(EBUSY);
	}
	/*
	 * Take a copy of everything worth logging while the task is still
	 * ours. The moment the lock is dropped another cpu can run a detached
	 * task to completion and reap it, and reading t->name after that
	 * dereferences a freed pointer.
	 */
	pid=t->pid;
	priority=t->priority;
	strlcpy(name,t->name?:"(unnamed)",sizeof(name));
	list_obj_add(&sched_tasks,&t->all);
	if(t->mm&&t->mm->reclaiming){
		/* Join an in-flight address-space pin without becoming runnable. */
		t->state=TASK_READY;
		t->mm_reclaiming=true;
		t->reclaim_was_ready=true;
	}else sched_enqueue_locked(t);
	sched_lock_release();
	log_verbose("queued task %"FMT_64" (%s) at priority %d",pid,name,priority);
	// kick a cpu parked in wfe
	sched_notify();
	return 0;
}

int task_set_priority(task*t,int priority){
	bool queued;
	if(unlikely(!t))RET(EINVAL);
	if(unlikely(priority<TASK_PRIORITY_HIGHEST))RET(EINVAL);
	if(unlikely(priority>TASK_PRIORITY_LOWEST))RET(EINVAL);
	if(unlikely(t->is_idle))RET(EPERM);
	sched_lock_acquire();
	/*
	 * A task that is already queued lives in the queue for its old
	 * priority. Take it out before the change and put it back after, or
	 * the bitmap and the queues stop agreeing and the task is lost.
	 */
		queued=t->state==TASK_READY&&t->queue_kind==TASK_QUEUE_READY&&
			!t->mm_reclaiming;
	if(queued)sched_dequeue_locked(t);
	t->priority=priority;
	if(queued)sched_enqueue_locked(t);
	sched_lock_release();
	return 0;
}

int task_detach(task*t){
	if(unlikely(!t))RET(EINVAL);
	sched_lock_acquire();
	/*
	 * Detaching hands the task to the reaper. Doing that while somebody is
	 * blocked in task_join() on it would let the reaper free it out from
	 * under the joiner.
	 */
	if(unlikely(!list_queue_empty(&t->exited.waiters))){
		sched_lock_release();
		RET(EBUSY);
	}
	t->detached=true;
	sched_lock_release();
	return 0;
}

int task_set_pgid(task*t,pid_t pgid){
	task*cur=task_current();
	if(unlikely(!t||pgid<0))RET(EINVAL);
	if(unlikely(!cur))RET(ESRCH);
	if(unlikely(t!=cur&&t->ppid!=cur->pid))RET(EPERM);
	if(pgid==0)pgid=t->pid;
	sched_lock_acquire();
	if(unlikely(t->sid!=cur->sid)){
		sched_lock_release();
		RET(EPERM);
	}
	t->pgid=pgid;
	sched_lock_release();
	return 0;
}

int task_set_sid(task*t){
	if(unlikely(!t))RET(EINVAL);
	sched_lock_acquire();
	if(unlikely(t->pgid==t->pid)){
		sched_lock_release();
		RET(EPERM);
	}
	t->sid=t->pid;
	t->pgid=t->pid;
	sched_lock_release();
	return 0;
}

int task_continue(task*t){
	bool woken=false;
	if(unlikely(!t))RET(EINVAL);
	sched_lock_acquire();
	if(t->state==TASK_STOPPED){
		t->stop_reported=false;
		sched_enqueue_locked(t);
		woken=true;
	}
	sched_lock_release();
	if(woken)sched_notify();
	return 0;
}

void task_stop_current(int sig){
	task*t=task_current(),*parent;
	if(unlikely(!t||t->is_idle))return;
	sched_lock_acquire();
	t->stop_signal=sig;
	t->stop_reported=false;
	t->state=TASK_STOPPED;
	sched_lock_release();
	if((parent=task_find_get(t->ppid))){
		signal_send(parent,SIGCHLD,SI_USER,0);
		task_put(parent);
	}
	schedule();
}

int task_wake(task*t){
	bool woken=false;
	if(unlikely(!t))RET(EINVAL);
	sched_lock_acquire();
	switch(t->state){
		case TASK_SLEEP:
		case TASK_UNINTERRUPT:
			if(t->waiting){
				list_queue_remove(&t->waiting->waiters,&t->node);
				t->waiting=NULL;
				t->queue_kind=TASK_QUEUE_NONE;
			}
			sched_enqueue_locked(t);
			woken=true;
			break;
		default:
			// already runnable, running or gone
			break;
	}
	sched_lock_release();
	if(woken)sched_notify();
	return 0;
}

void task_yield(void){
	task*t;
	if(unlikely(!sched_enabled)){
		cpu_relax();
		return;
	}
	if(likely((t=task_current()))){
		t->slice=TASK_SLICE_DEFAULT;
		t->need_resched=false;
	}
	schedule();
}

void task_block(task_state state){
	task*t;
	if(unlikely(!(t=task_current())))return;
	if(WARN_WITH(t->is_idle,"the idle task must not block"))return;
	if(state!=TASK_UNINTERRUPT)state=TASK_SLEEP;
	sched_lock_acquire();
	t->state=state;
	sched_lock_release();
	/*
	 * A concurrent task_wake between the unlock and schedule() is safe:
	 * it puts us on the run queue as TASK_READY, and schedule() then
	 * either picks us straight back up or leaves us queued.
	 */
	schedule();
}

void task_msleep(uint64_t ms){
	task*t;
	if(unlikely(!sched_enabled||!timer_is_initialized())){
		msleep(ms);
		return;
	}
	if(unlikely(!(t=task_current())||t->is_idle)){
		msleep(ms);
		return;
	}
	if(unlikely(ms==0)){
		task_yield();
		return;
	}
	sched_lock_acquire();
	// wake_at is also the "sleeping on time" flag, so never store zero
	t->wake_at=timer_read_milliseconds()+ms;
	if(unlikely(t->wake_at==0))t->wake_at=1;
	t->state=TASK_SLEEP;
	sched_timed_add_locked(t);
	sched_lock_release();
	schedule();
}

/*
 * The same sleep, but a signal cuts it short. The deadline is re-checked in
 * a loop because a wake up can always be spurious, and the signal test has
 * to happen under the same sched_lock hold that marks the task asleep: a
 * signal posted between the two would otherwise find nothing to wake and be
 * lost until the deadline expired anyway.
 */
int task_msleep_interruptible(uint64_t ms){
	task*t;
	uint64_t deadline;
	if(unlikely(!sched_enabled||!timer_is_initialized())){
		msleep(ms);
		return 0;
	}
	if(unlikely(!(t=task_current())||t->is_idle)){
		msleep(ms);
		return 0;
	}
	if(unlikely(ms==0)){
		task_yield();
		return 0;
	}
	deadline=timer_read_milliseconds()+ms;
	for(;;){
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline)return 0;
		sched_lock_acquire();
		if(signal_pending(t)){
			sched_lock_release();
			RET(EINTR);
		}
		t->wake_at=deadline?:1;
		t->state=TASK_SLEEP;
		sched_timed_add_locked(t);
		sched_lock_release();
		schedule();
		if(signal_pending(t))RET(EINTR);
	}
}

/*
 * Block until a signal arrives, with no deadline at all. rt_sigsuspend is
 * the only caller, and it loops on its own condition, so a spurious wake up
 * costs nothing.
 */
void task_sleep_interruptible(void){
	task*t;
	if(unlikely(!sched_enabled)||unlikely(!(t=task_current())||t->is_idle)){
		msleep(1);
		return;
	}
	sched_lock_acquire();
	if(signal_pending(t)){
		sched_lock_release();
		return;
	}
	/*
	 * A short deadline rather than an indefinite block. Nothing here can
	 * lose a wake up that way, and a task that somehow misses its signal
	 * still makes progress instead of hanging the machine.
	 */
	t->wake_at=timer_read_milliseconds()+10;
	if(unlikely(t->wake_at==0))t->wake_at=1;
	t->state=TASK_SLEEP;
	sched_timed_add_locked(t);
	sched_lock_release();
	schedule();
}

static noreturn void task_exit_common(int code,int sig){
	task*t=task_current();
	task*parent;
	mm_struct*mm;
	list*l;
	PANIC_IF(!t,"task_exit() called without a current task");
	PANIC_IF(t->is_idle,"the idle task must never exit");
	log_verbose(
		"task %"FMT_64" (%s) exited with code %d",
		t->pid,t->name?:"(unnamed)",code
	);
	sched_check_stack(t);
	/* A new getty must be able to acquire a tty after this session ends. */
	if(t->pid==t->sid)tty_release_session(t->sid);
	perf_task_exit(t);
	/*
	 * User pages must leave at process exit, not when the zombie is waited
	 * for.  Besides matching normal process semantics, this is what lets an
	 * OOM allocator wait for a killed address space to return physical pages.
	 * TTBR0 can be dropped here: the kernel stack and text live in TTBR1.
	 */
	sched_lock_acquire();
	/* An exiting task must never leave a stale run/wait queue link behind. */
	if(t->queue_kind==TASK_QUEUE_READY){
		sched_unlink_ready_locked(t);
		t->waiting=NULL;
	}else if(t->queue_kind==TASK_QUEUE_WAIT){
		if(t->waiting)list_queue_remove(&t->waiting->waiters,&t->node);
		t->waiting=NULL;
		t->queue_kind=TASK_QUEUE_NONE;
	}
	sched_timed_remove_locked(t);
	t->wake_at=0;
	mm=t->mm;
	t->mm=NULL;
	t->mm_releasing=mm!=NULL;
	t->exit_code=code;
	t->exit_signal=sig;
	t->state=TASK_ZOMBIE;
	__atomic_add_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
	/* PID 1 does not issue wait4, so orphaned descendants become reapable. */
	if((l=list_first(sched_tasks)))do{
		container_val(c,l,task,all);
		if(c->ppid!=t->pid)continue;
		c->ppid=1;
		c->detached=true;
	}while((l=list_next(l)));
	sched_lock_release();
	if(mm){
		mm_deactivate();
		mm_unref(mm);
		sched_lock_acquire();
		t->mm_releasing=false;
		sched_lock_release();
	}
	if((parent=task_find_get(t->ppid))){
		signal_send(parent,SIGCHLD,SI_USER,0);
		task_put(parent);
	}
	schedule();
	panic("zombie task %"FMT_64" was scheduled again",t->pid);
}

noreturn void task_exit(int code){
	task_exit_common(code,0);
}

noreturn void task_exit_signal(int sig){
	task_exit_common(128+sig,sig);
}

intn_t task_wait4(pid_t pid,int*status,int options){
	bool child;
	list*l;
	task*cur=task_current(),*dead;
	pid_t out;
	int st;
	if(unlikely(!cur))return -ECHILD;
	for(;;){
		child=false,dead=NULL,out=0,st=0;
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			if(t->ppid!=cur->pid)continue;
			if(pid>0&&t->pid!=pid)continue;
			if(pid==0&&t->pgid!=cur->pgid)continue;
			if(pid<-1&&t->pgid!=-pid)continue;
			child=true;
			if(t->state==TASK_STOPPED&&!t->stop_reported&&(options&2)){
				t->stop_reported=true;
				out=t->pid;
				st=((t->stop_signal&0xff)<<8)|0x7f;
				break;
			}
			if(t->state!=TASK_ZOMBIE||t->oncpu)continue;
			out=t->pid;
			st=t->exit_signal?(t->exit_signal&0x7f):((t->exit_code&0xff)<<8);
			list_obj_strip(&sched_tasks,&t->all);
			if(likely(__atomic_load_n(
				&sched_zombie_count,__ATOMIC_RELAXED
			)>0))__atomic_sub_fetch(
				&sched_zombie_count,1,__ATOMIC_RELEASE
			);
			dead=t;
			break;
		}while((l=list_next(l)));
		sched_lock_release();
		if(out){
			if(status)*status=st;
			if(dead)task_free(dead);
			return out;
		}
		if(!child)return -ECHILD;
		if(options&1)return 0;
		if(task_msleep_interruptible(10)!=0)return -EINTR;
	}
}

int task_join(task*t,int*code){
	task*cur=task_current();
	if(unlikely(!t))RET(EINVAL);
	if(unlikely(t==cur))RET(EDEADLK);
	if(unlikely(t->is_idle))RET(EINVAL);
	for(;;){
		sched_lock_acquire();
		/*
		 * detached has to be re-checked under the lock on every pass.
		 * A concurrent task_detach() hands the task to the reaper, and
		 * joining it after that would read and free memory the reaper
		 * has already released.
		 */
		if(unlikely(t->detached)){
			sched_lock_release();
			RET(EINVAL);
		}
		/*
		 * Only reap once the task has published that it is off its
		 * cpu. Between task_exit() setting TASK_ZOMBIE and
		 * sched_post_switch() clearing oncpu its registers are still
		 * live on the cpu it is leaving, and freeing it there would
		 * pull the stack out from under that cpu.
		 */
		if((t->state==TASK_ZOMBIE||t->state==TASK_DEAD)&&!t->oncpu)break;
		if(unlikely(!sched_enabled||!cur||cur->is_idle)){
			// no task context to block in, all we can do is spin
			sched_lock_release();
			cpu_relax();
			continue;
		}
		if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD){
			// exited but still switching off, give that cpu a moment
			sched_lock_release();
			cpu_relax();
			continue;
		}
		/*
		 * Registering on the queue and observing the state happen under
		 * the same lock as the TASK_ZOMBIE transition, so the wake up
		 * can not be lost.
		 */
		wait_queue_add_locked(&t->exited,cur);
		sched_lock_release();
		schedule();
	}
	// the loop above breaks while still holding sched_lock
	if(unlikely(t->state==TASK_DEAD)){
		sched_lock_release();
		RET(ESRCH);
	}
	if(code)*code=t->exit_code;
	list_obj_strip(&sched_tasks,&t->all);
	if(likely(__atomic_load_n(&sched_zombie_count,__ATOMIC_RELAXED)>0))
		__atomic_sub_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
	sched_lock_release();
	task_free(t);
	return 0;
}

// move every task whose sleep deadline has expired back to the run queue
static void sched_wake_expired(void){
	uint64_t next=__atomic_load_n(&sched_next_wake,__ATOMIC_ACQUIRE);
	uint64_t now;
	bool woken=false;
	if(!next)return;
	now=timer_read_milliseconds();
	if(now<next)return;
	/* Only one CPU handles a published deadline. Other CPUs must not form a
	 * lock convoy behind it when the same timer interrupt wakes all of them. */
	if(!__atomic_compare_exchange_n(
		&sched_next_wake,&next,0,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
	))return;
	sched_lock_acquire();
	while(sched_timed.head){
		task*t=container_of(sched_timed.head,task,timer_node);
		if(now<t->wake_at)break;
		(void)list_queue_pop(&sched_timed);
		t->timed_queued=false;
		if(t->state!=TASK_SLEEP&&t->state!=TASK_UNINTERRUPT){
			t->wake_at=0;
			continue;
		}
		if(t->waiting){
			list_queue_remove(&t->waiting->waiters,&t->node);
			t->waiting=NULL;
			t->queue_kind=TASK_QUEUE_NONE;
		}
		sched_enqueue_locked(t);
		woken=true;
	}
	sched_timed_publish_locked();
	sched_lock_release();
	if(woken)sched_notify();
}

// release detached tasks that already left their stack behind
static void sched_reap(void){
	list*l,*n;
	task*dead;
	if(__atomic_load_n(&sched_zombie_count,__ATOMIC_ACQUIRE)==0)return;
	if(__atomic_exchange_n(&sched_reap_running,true,__ATOMIC_ACQ_REL))return;
	for(;;){
		dead=NULL;
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			n=list_next(l);
			container_val(t,l,task,all);
			if(t->state!=TASK_ZOMBIE)continue;
			if(!t->detached)continue;
			// still switching off its stack
			if(t->oncpu)continue;
			list_obj_strip(&sched_tasks,&t->all);
			if(likely(__atomic_load_n(
				&sched_zombie_count,__ATOMIC_RELAXED
			)>0))__atomic_sub_fetch(
				&sched_zombie_count,1,__ATOMIC_RELEASE
			);
			dead=t;
			break;
		}while((l=n));
		sched_lock_release();
		if(!dead)break;
		log_verb(
			"reaped task %"FMT_64" (%s) exit code %d",
			dead->pid,dead->name?:"(unnamed)",dead->exit_code
		);
		task_free(dead);
	}
	__atomic_store_n(&sched_reap_running,false,__ATOMIC_RELEASE);
}

/*
 * Look a task up by pid. Declared since the scheduler was written but never
 * implemented, so anything that wanted to name a task by number had nothing
 * to call. A task that has exited but not yet been reaped is still on the
 * list and is deliberately still findable, which is what lets a waiter see
 * the exit code.
 */
task*task_find(pid_t pid){
	list*l;
	task*found=NULL;
	if(unlikely(pid<=0))return NULL;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->pid!=pid)continue;
		found=t;
		break;
	}while((l=list_next(l)));
	sched_lock_release();
	return found;
}

task*task_find_get(pid_t pid){
	list*l;
	task*found=NULL;
	if(unlikely(pid<=0))return NULL;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->pid!=pid)continue;
		found=task_get(t);
		break;
	}while((l=list_next(l)));
	sched_lock_release();
	return found;
}

size_t task_snapshot_get(task**out,size_t cap){
	list*l;
	size_t n=0;
	if(unlikely(!out||cap==0))return 0;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(n>=cap)break;
		if(task_get(t))out[n++]=t;
	}while((l=list_next(l)));
	sched_lock_release();
	return n;
}

int task_pid_snapshot(
	pid_t*out,size_t cap,size_t*written,size_t*total
){
	list*l;
	size_t count=0,copied=0;
	if(unlikely(!written||!total||(!out&&cap)))RET(EINVAL);
	*written=0,*total=0;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->pid<=0||t->is_idle)continue;
		if(copied<cap)out[copied++]=t->pid;
		count++;
	}while((l=list_next(l)));
	sched_lock_release();
	*written=copied,*total=count;
	return 0;
}

int task_info_get(pid_t pid,task_info_snapshot*out){
	list*l;
	if(unlikely(pid<=0||!out))RET(EINVAL);
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->pid!=pid||t->is_idle)continue;
		memzero(out,sizeof(*out));
		out->pid=t->pid,out->ppid=t->ppid;
		out->pgid=t->pgid,out->sid=t->sid;
		out->state=t->state,out->priority=t->priority;
		strlcpy(out->name,t->name?:"",sizeof(out->name));
		sched_lock_release();
		return 0;
	}while((l=list_next(l)));
	sched_lock_release();
	RET(ENOENT);
}

int task_cmdline_copy(pid_t pid,char*out,size_t cap,size_t*needed){
	list*l;
	int r=ENOENT;
	if(unlikely(pid<=0||!needed||(!out&&cap)))RET(EINVAL);
	*needed=0;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->pid!=pid||t->is_idle)continue;
		*needed=t->cmdline_len;
		if(!out&&cap==0)r=0;
		else if(cap<t->cmdline_len)r=ENOSPC;
		else{
			if(t->cmdline_len)memcpy(out,t->cmdline,t->cmdline_len);
			r=0;
		}
		break;
	}while((l=list_next(l)));
	sched_lock_release();
	return r;
}

mm_struct*task_mm_reclaim_begin(task*t){
	mm_struct*mm=NULL;
	task*cur=task_current();
	list*l;
	if(unlikely(!t))return NULL;
	sched_lock_acquire();
	/* The current task may hold mm->lock or PTE pointers during allocation. */
	if(t==cur||t->mm_reclaiming||!t->mm||t->mm_releasing||t->mm->reclaiming)goto out;
	mm=t->mm;
	/*
	 * Preflight every sharer before changing any state. One task still live
	 * on another CPU makes the whole address space unsafe to reclaim.
	 */
	if((l=list_first(sched_tasks)))do{
		container_val(peer,l,task,all);
		if(peer->mm!=mm)continue;
		if(peer->mm_reclaiming||peer->mm_releasing)goto fail;
		/* A blocked task still owns its CPU until sched_post_switch(). */
		if(peer!=cur&&peer->oncpu)goto fail;
		if(peer->state==TASK_RUNNING){
			if(peer!=cur)goto fail;
		}else if(peer->state!=TASK_READY&&peer->state!=TASK_SLEEP&&
		         peer->state!=TASK_UNINTERRUPT)goto fail;
	}while((l=list_next(l)));
	mm->reclaiming=true;
	if((l=list_first(sched_tasks)))do{
		container_val(peer,l,task,all);
		if(peer->mm!=mm)continue;
		if(peer->state==TASK_READY){
			sched_dequeue_locked(peer);
			peer->reclaim_was_ready=true;
		}
		peer->mm_reclaiming=true;
	}while((l=list_next(l)));
	mm_ref(mm);
	goto out;
	fail:
	mm=NULL;
	out:
	sched_lock_release();
	return mm;
}

void task_mm_reclaim_end(mm_struct*mm){
	bool notify=false;
	list*l;
	if(unlikely(!mm))return;
	sched_lock_acquire();
	mm->reclaiming=false;
	if((l=list_first(sched_tasks)))do{
		bool ready,wake;
		container_val(t,l,task,all);
		if(t->mm!=mm||!t->mm_reclaiming)continue;
		ready=t->reclaim_was_ready;
		wake=t->reclaim_wake_pending;
		t->reclaim_was_ready=false;
		t->reclaim_wake_pending=false;
		t->mm_reclaiming=false;
		if(ready&&t->state==TASK_READY)sched_enqueue_locked(t);
		else if(wake&&(t->state==TASK_SLEEP||t->state==TASK_UNINTERRUPT))
			sched_enqueue_locked(t);
		if(ready||wake)notify=true;
	}while((l=list_next(l)));
	sched_lock_release();
	mm_unref(mm);
	if(notify)sched_notify();
}

void sched_dump(void){
	list*l;
	size_t n=0;
	sched_lock_acquire();
	log_verb(
		"%"FMT_S" runnable, %"FMT_S" timed sleepers",
		__atomic_load_n(&sched_ready_count,__ATOMIC_RELAXED),
		sched_timed_count
	);
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		n++;
		log_verb(
			"  pid %-4"FMT_64" %-16s %-16s prio %2d switches %"FMT_U64,
			t->pid,t->name?:"(unnamed)",
			task_state_to_str(t->state,"unknown"),
			t->priority,t->switches
		);
	}while((l=list_next(l)));
	log_verb("%"FMT_S" tasks total",n);
	sched_lock_release();
}

int sched_init_cpu(void){
	char name[32];
	cpu*c;
	sched_cpu*sc;
	task*idle;
	if(unlikely(!(c=cpu_get_current())))RET(ENODEV);
	if(unlikely(!(sc=cpu_sched(c))))RET(ERANGE);
	if(sc->idle)return 0;
	if(unlikely(!(idle=task_new_idle())))RET(ENOMEM);
	snprintf(name,sizeof(name),"idle/%"FMT_UN,c->index);
	if(unlikely(!(idle->name=strdup(name)))){
		idle->state=TASK_NEW;
		task_free(idle);
		RET(ENOMEM);
	}
	/*
	 * The idle task has no stack of its own, it keeps running on the
	 * boot stack this cpu was started with. Its context is filled in by
	 * the first arch_task_switch() that switches away from it.
	 */
	idle->is_idle=true;
	idle->detached=true;
	idle->scope=TASK_KERN;
	idle->priority=TASK_PRIORITY_IDLE;
	idle->state=TASK_RUNNING;
	idle->oncpu=c;
	idle->stack=NULL;
	idle->stack_len=0;
	arch_task_init_context(&idle->ctx);
	sc->owner=c;
	sc->idle=idle;
	sc->prev=NULL;
	sc->next=NULL;
	sc->switching=false;
	c->task=idle;
	sched_lock_acquire();
	list_obj_add(&sched_tasks,&idle->all);
	sched_lock_release();
	log_verb("cpu %"FMT_UN" idle task is pid 0",c->index);
	return 0;
}

void sched_start(void){
	int r;
	if(sched_is_enabled())return;
	if(irq_is_ready()&&
	   ((r=irq_register(
		SCHED_WAKE_SGI,sched_wake_ipi,NULL,"scheduler-wakeup"
	   ))==0||r==EEXIST)){
		irq_enable(SCHED_WAKE_SGI);
		__atomic_store_n(&sched_ipi_ready,true,__ATOMIC_RELEASE);
	}
	__atomic_store_n(&sched_enabled,true,__ATOMIC_RELEASE);
	/* Wake secondary cpus parked in secondary_main()'s wfe loop. */
	cpu_send();
	log_verb("scheduler enabled");
}

noreturn void sched_idle_loop(void){
	cpu*c=cpu_get_current();
	uint64_t idle_bit;
	PANIC_IF(!c,"idle loop started on an unknown cpu");
	PANIC_IF(sched_init_cpu()!=0,"cannot create the idle task: %s",strerr);
	log_verb("cpu %"FMT_UN" entered the scheduler idle loop",c->index);
	while(kernel_running){
		runnable_t*todo;
		uintn_t flags;
		// cross cpu work item handoff, kept for the cpu bring up code
		if(unlikely((todo=c->todo))){
			c->todo=NULL;
			todo(c);
		}
		schedule();
		flags=irq_save();
		__atomic_add_fetch(&sched_idle_count,1,__ATOMIC_RELEASE);
		idle_bit=c->index<64?ULL(1)<<c->index:0;
		if(idle_bit)__atomic_fetch_or(
			&sched_idle_mask,idle_bit,__ATOMIC_RELEASE
		);
		/* Pair runnable publication with the idle announcement. If another
		 * idle CPU is already dispatching, wait for its follow-up event. */
		if((__atomic_load_n(&sched_ready_count,__ATOMIC_ACQUIRE)>0&&
		    (__atomic_load_n(&sched_ipi_ready,__ATOMIC_ACQUIRE)||
		     !__atomic_load_n(&sched_idle_dispatching,__ATOMIC_ACQUIRE)))||
		   c->todo){
			if(idle_bit)__atomic_fetch_and(
				&sched_idle_mask,~idle_bit,__ATOMIC_RELEASE
			);
			__atomic_sub_fetch(&sched_idle_count,1,__ATOMIC_RELEASE);
			irq_restore(flags);
			continue;
		}
		/* A periodic clockevent wakes WFE for deadline processing. Only early
		 * boot platforms without one need to poll an outstanding deadline. */
		if(__atomic_load_n(&sched_next_wake,__ATOMIC_ACQUIRE)&&
		   !clockevent_is_initialized())cpu_relax();
		else if(idle_bit&&__atomic_load_n(
			&sched_ipi_ready,__ATOMIC_ACQUIRE
		))cpu_wait_interrupt();
		else cpu_wait();
		if(idle_bit)__atomic_fetch_and(
			&sched_idle_mask,~idle_bit,__ATOMIC_RELEASE
		);
		__atomic_sub_fetch(&sched_idle_count,1,__ATOMIC_RELEASE);
		irq_restore(flags);
	}
	cpu_freeze();
}

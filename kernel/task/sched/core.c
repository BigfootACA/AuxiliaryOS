/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Task scheduler
 *
 * A priority aware round robin scheduler over a single global run queue.
 * A task gives the cpu up by calling schedule(), task_yield(), task_block()
 * or task_msleep(), or by exiting. sched_tick() maintains time slices, and a
 * wake can also request preemption of a busy cpu so I/O waiters run promptly.
 *
 * Locking: sched_lock protects the run queue, the global task list, every
 * task state field and every wait queue. It is never held across
 * arch_task_switch().
 *
 */

#include"sched-private.h"
#include<kernel/core/rcupdate.h>
#include<kernel/mm/lmk.h>
#include<kernel/mm/numa.h>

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
static_assert(
	SCHED_PRIORITY_COUNT<=64,
	"the run queue bitmap is one word, so priorities must fit in it"
);
list_queue sched_ready[SCHED_PRIORITY_COUNT];
uint64_t sched_ready_map=0;
size_t sched_ready_count=0;
size_t sched_unbound_ready=0;
size_t sched_idle_count=0;
uint64_t sched_idle_mask=0;
uint64_t sched_exclusive_mask=0;
bool sched_idle_dispatching=false;
bool sched_ipi_ready=false;
bool sched_notify_pending=false;
// more than one NUMA node has cpus
bool sched_remote_nodes=false;

// a priority that cannot index the array would corrupt whatever is next to it
static unsigned sched_priority_of(task*t){
	int p=t->priority;
	if(unlikely(p<0))p=0;
	if(unlikely(p>=(int)SCHED_PRIORITY_COUNT))p=SCHED_PRIORITY_COUNT-1;
	return (unsigned)p;
}

// deadline ordered sleepers, independently linked from run and wait queues
list_queue sched_timed=list_queue_initiator;
size_t sched_timed_count=0;
uint64_t sched_next_wake=0;

// number of tasks that have exited and not been released yet
size_t sched_zombie_count=0;

/*
 * This is also the secondary-cpu startup gate.  Publish it with release
 * semantics only after every boot-time service used by scheduled tasks is
 * ready; secondary_main() observes it with acquire semantics before entering
 * the idle loop.
 */
bool sched_enabled=false;

/*
 * Per cpu scheduler state. cpu->index is a small dense index into
 * cpus_virt_map, which has exactly this many slots.
 */
sched_cpu sched_cpus[SCHED_MAX_CPUS];
static uintn_t sched_boot_irq_flags;
static bool sched_boot_lock_held;
static unsigned sched_boot_unlock_work;
static void(*const sched_unlock_run[SCHED_UNLOCK_COUNT])(void)={
	[SCHED_UNLOCK_RCU]=rcu_run_deferred,
	[SCHED_UNLOCK_LMK]=mm_lmk_run_deferred,
	[SCHED_UNLOCK_LOG]=log_state_run_deferred,
};

// wake every timed sleeper whose deadline has passed, cheap when there are none
sched_cpu*sched_cpu_get(cpu*c){
	if(unlikely(!c))return NULL;
	if(unlikely(c->index>=SCHED_MAX_CPUS))return NULL;
	return &sched_cpus[c->index];
}

static uintn_t sched_context_sp(const task*t){
	return t?arch_task_context_sp(&t->ctx):0;
}

void sched_check_context(const task*t){
	uintn_t lo,hi,sp;
	if(unlikely(!t||!t->stack||t->stack_len==0))return;
	lo=(uintn_t)t->stack;
	hi=lo+t->stack_len;
	sp=sched_context_sp(t);
	PANIC_IF(
		hi<lo||sp<lo||sp>hi||(sp&(ARCH_TASK_STACK_ALIGN-1)),
		"task %"FMT_64" (%s) has context SP 0x%"FMT_HN
		" outside stack [0x%"FMT_HN",0x%"FMT_HN"]",
		(int64_t)t->pid,t->name?:"(unnamed)",sp,lo,hi
	);
}

void sched_lock_acquire(void){
	sched_cpu*sc=sched_cpu_get(cpu_get_current());
	uintn_t flags=irq_save();
	/* IRQs stay masked while it is held, so only the holder itself gets here. */
	PANIC_IF(
		sc&&sc->lock_held&&spinlock_locked(&sched_lock),
		"CPU %"FMT_UN" takes sched_lock while holding it",sc->owner?sc->owner->index:0
	);
	if(sc)sc->lock_irq_flags=flags;
	else sched_boot_irq_flags=flags;
	spinlock_lock(&sched_lock);
	if(sc)sc->lock_held=true;
	else sched_boot_lock_held=true;
}

bool sched_lock_held(void){
	sched_cpu*sc=sched_cpu_get(cpu_get_current());
	return sc?sc->lock_held:sched_boot_lock_held;
}

void sched_lock_release(void){
	sched_cpu*sc=sched_cpu_get(cpu_get_current());
	uintn_t flags=sc?sc->lock_irq_flags:sched_boot_irq_flags;
	unsigned*owed=sc?&sc->unlock_work:&sched_boot_unlock_work,work;
	WARN_ON(!sched_lock_held());
	work=*owed;
	*owed=0;
	if(sc)sc->lock_held=false;
	else sched_boot_lock_held=false;
	spinlock_unlock(&sched_lock);
	irq_restore(flags);
	if(__atomic_exchange_n(&sched_notify_pending,false,__ATOMIC_ACQ_REL))
		sched_notify();
	for(;unlikely(work);work&=work-1)sched_unlock_run[__builtin_ctz(work)]();
}

bool sched_unlock_defer(sched_unlock_work work){
	sched_cpu*sc=sched_cpu_get(cpu_get_current());
	if(!sched_lock_held())return false;
	*(sc?&sc->unlock_work:&sched_boot_unlock_work)|=1U<<work;
	return true;
}

task*task_current(void){
	cpu*c=cpu_get_current();
	return likely(c)?c->task:NULL;
}

bool sched_is_enabled(void){
	return __atomic_load_n(&sched_enabled,__ATOMIC_ACQUIRE);
}

/* Blocking is valid in task context; open spinlock or irq_save() sections are not. */
bool sched_can_block(void){
	task*t;
	cpu*c;
	if(!sched_is_enabled()||!timer_is_initialized())return false;
	if(!(t=task_current())||t->is_idle)return false;
	return (c=cpu_get_current())!=NULL&&!c->irq_frame&&
		!c->atomic_depth&&!c->spinlock_depth;
}

size_t sched_runnable_count(void){
	return __atomic_load_n(&sched_ready_count,__ATOMIC_ACQUIRE);
}

void sched_notify(void){
	uint64_t bit,mask=0;
	if(sched_lock_held()){
		__atomic_store_n(&sched_notify_pending,true,__ATOMIC_RELEASE);
		return;
	}
	if(__atomic_load_n(&sched_idle_count,__ATOMIC_ACQUIRE)==0)return;
	if(__atomic_load_n(&sched_ipi_ready,__ATOMIC_ACQUIRE))for(;;){
		mask=0;
		uint64_t idle=__atomic_load_n(&sched_idle_mask,__ATOMIC_ACQUIRE);
		uint64_t exclusive=__atomic_load_n(&sched_exclusive_mask,__ATOMIC_ACQUIRE);
		sched_lock_acquire();
		for(unsigned p=0;p<SCHED_PRIORITY_COUNT;p++)
		for(list*l=sched_ready[p].head;l;l=list_next(l)){
			container_val(t,l,task,node);
			if(t->state!=TASK_READY||t->queue_kind!=TASK_QUEUE_READY||t->oncpu)continue;
			if(t->bound_cpu){
				unsigned index=(unsigned)t->bound_cpu->index;
				if(index<64&&(idle&(ULL(1)<<index)))mask|=ULL(1)<<index;
			}else{
				uint64_t allowed=0;
				for(unsigned index=0;index<64;index++)
					if(cpumask_test(&t->affinity,index)&&
						cpumask_test(&t->cpuset_cpus,index))
						allowed|=ULL(1)<<index;
				mask|=allowed&idle&~exclusive;
			}
		}
		sched_lock_release();
		/* Every addressable idle CPU already has a wakeup pending. */
		if(!mask){
			cpu_send();
			return;
		}
		bit=ULL(1)<<__builtin_ctzll(mask);
		uint64_t original=__atomic_load_n(&sched_idle_mask,__ATOMIC_ACQUIRE);
		if(!(original&bit))continue;
		if(!__atomic_compare_exchange_n(&sched_idle_mask,&original,original&~bit,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))continue;
		if(irq_send_ipi(SCHED_WAKE_SGI,bit)==0)return;
		__atomic_fetch_or(&sched_idle_mask,bit,__ATOMIC_RELEASE);
		break;
	}
	/* Controllers without scheduler IPIs retain the broadcast WFE path. */
	cpu_send();
}

bool sched_wake_ipi(unsigned irq,void*arg){
	(void)irq,(void)arg;
	return true;
}

void sched_timed_publish_locked(void){
	uint64_t next=0;
	if(sched_timed.head){
		task*t=container_of(sched_timed.head,task,timer_node);
		next=t->wake_at;
	}
	__atomic_store_n(&sched_timed_count,sched_timed.count,__ATOMIC_RELEASE);
	__atomic_store_n(&sched_next_wake,next,__ATOMIC_RELEASE);
	clockevent_set_deadline(next);
}

void sched_timed_remove_locked(task*t){
	if(unlikely(!t)||!t->timed_queued)return;
	list_queue_remove(&sched_timed,&t->timer_node);
	t->timed_queued=false;
	sched_timed_publish_locked();
}

static bool sched_link_ready_locked(task*t){
	if(unlikely(!t))return false;
	// the idle task is never queued, it is only used as a fallback
	if(unlikely(t->is_idle))return false;
	if(unlikely(t->state==TASK_ZOMBIE||t->state==TASK_DEAD))return false;
	if(unlikely(t->handoff_frozen)){
		/* SIGCONT/SIGKILL may release a job-control stop, but only rollback
		 * may publish its saved context on a runnable queue. */
		if(t->state==TASK_STOPPED)t->state=TASK_READY;
		return false;
	}
	sched_timed_remove_locked(t);
	t->wake_at=0;
	/* A reclaimer owns the address space; remember the wake for its release. */
	if(unlikely(t->mm_reclaiming)){
		t->reclaim_wake_pending=true;
		return false;
	}
	/*
	 * A task may be woken just before the cpu that put it to sleep switches
	 * away. Make the operation idempotent instead of linking the same node a
	 * second time. A wait-queue link is removed before making the task ready.
	 */
	if(t->queue_kind==TASK_QUEUE_READY){
		t->state=TASK_READY;
		return false;
	}
	if(t->queue_kind==TASK_QUEUE_WAIT)wait_queue_remove_task_locked(t);
	PANIC_IF(
		t->node.prev||t->node.next,
		"task %"FMT_64" (%s) has a stale queue link",
		(int64_t)t->pid,t->name?:"(unnamed)"
	);
	t->waiting=NULL;
	/*
	 * A wake can arrive before the sleeping task has switched off its cpu.
	 * Record that it is runnable, but do not expose it through the global
	 * queue until sched_post_switch() has retired the live cpu context.
	 */
	t->state=TASK_READY;
	if(unlikely(t->oncpu))return false;
	if(!t->bound_cpu){
		cpu*current=cpu_get_current();
		int nid=current?
			__atomic_load_n(&current->numa_nid,__ATOMIC_RELAXED):-1;
		if(nid>=0)t->node_nid=nid;
	}
	/*
	 * Remember which queue it went into. Priority can be changed while a
	 * task is queued, and the only way to take it out again is to know
	 * where it was put.
	 */
	t->queued_priority=sched_priority_of(t);
	list_queue_push(&sched_ready[t->queued_priority],&t->node);
	t->queue_kind=TASK_QUEUE_READY;
	sched_ready_map|=BIT(t->queued_priority);
	if(t->bound_cpu)__atomic_add_fetch(&sched_cpus[t->bound_cpu->index].bound_ready,1,__ATOMIC_RELEASE);
	else __atomic_add_fetch(&sched_unbound_ready,1,__ATOMIC_RELEASE);
	__atomic_add_fetch(&sched_ready_count,1,__ATOMIC_RELEASE);
	return true;
}

void sched_enqueue_locked(task*t){
	(void)sched_link_ready_locked(t);
}

bool sched_wake_link_locked(task*t){
	if(sched_link_ready_locked(t))return true;
	/* It was already runnable: the new wake still reports work. */
	return t->state==TASK_READY&&t->queue_kind==TASK_QUEUE_READY;
}

bool sched_wake_defer_locked(sched_cpu*sc){
	/* sched_post_switch() wakes waiters before the incoming task runs. */
	return sc&&!sc->switching;
}

void sched_enqueue_wake_locked(task*t){
	if(!sched_wake_link_locked(t))return;
	/*
	 * A wake normally means an I/O or IPC waiter can make progress, while
	 * the running task is often CPU bound. A task that is already ready
	 * still reports new work, so both cases become the next wake target.
	 */
	task*current=task_current();
	if(!current||current==t||current->is_idle)return;
	if(__atomic_load_n(&sched_idle_count,__ATOMIC_ACQUIRE))return;
	cpu*c=cpu_get_current();
	if(!c)return;
	sched_cpu*sc=sched_cpu_get(c);
	if(!sched_wake_defer_locked(sc))return;
	if(!sched_handoff_eligible_locked(t,c))return;
	if(!sched_task_eligible_locked(t,c))return;
	if(sched_priority_of(t)>sched_priority_of(current))return;
	uint64_t now=timer_read_milliseconds();
	if(now<sc->wake_protect_until)return;
	sc->wake_protect_until=now+TASK_SLICE_MS;
	if(sc->wake_target&&sc->wake_target!=t)sc->wake_target->wake_target_cpu=NULL;
	sc->wake_target=t;
	t->wake_target_cpu=sc;
	current->need_resched=true;
}

void sched_unlink_ready_locked(task*t){
	unsigned p;
	if(unlikely(!t||t->queue_kind!=TASK_QUEUE_READY))return;
	if(t->wake_target_cpu){
		if(t->wake_target_cpu->wake_target==t)t->wake_target_cpu->wake_target=NULL;
		t->wake_target_cpu=NULL;
	}
	p=t->queued_priority;
	PANIC_IF(
		p>=SCHED_PRIORITY_COUNT||
		(!t->node.prev&&!t->node.next&&sched_ready[p].head!=&t->node),
		"task %"FMT_64" (%s) is marked ready but is not linked",
		(int64_t)t->pid,t->name?:"(unnamed)"
	);
	list_queue_remove(&sched_ready[p],&t->node);
	if(t->bound_cpu)__atomic_sub_fetch(&sched_cpus[t->bound_cpu->index].bound_ready,1,__ATOMIC_RELEASE);
	else __atomic_sub_fetch(&sched_unbound_ready,1,__ATOMIC_RELEASE);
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
	if(unlikely(!t))return;
	sched_timed_remove_locked(t);
	if(unlikely(!t->wake_at))return;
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
bool sched_task_eligible_locked(task*t,cpu*c){
	if(t->bound_cpu)return t->bound_cpu==c;
	return cpumask_test(&t->affinity,(unsigned)c->index)&&
		cpumask_test(&t->cpuset_cpus,(unsigned)c->index);
}

static task*sched_take_locked(task*t){
	sched_unlink_ready_locked(t);
	t->state=TASK_RUNNING;
	return t;
}

/*
 * The woken task must start before its same-priority peers, so return it
 * before walking the FIFO queue. A target that is no longer usable, or that
 * belongs to another priority, is dropped instead of blocking a higher one.
 */
task*sched_wake_target_locked(sched_cpu*sc,unsigned priority,cpu*current){
	task*target=sc?sc->wake_target:NULL;
	if(!target)return NULL;
	if(
		sched_priority_of(target)!=priority||
		target->state!=TASK_READY||
		target->queue_kind!=TASK_QUEUE_READY||
		target->oncpu||
		!sched_handoff_eligible_locked(target,current)||
		!sched_task_eligible_locked(target,current)
	){
		sc->wake_target=NULL;
		target->wake_target_cpu=NULL;
		return NULL;
	}
	return target;
}

static unsigned sched_node_distance(sched_cpu*sc,int node){
	if(!sc||node<0||(unsigned)node>=NUMA_MAX_NODES)
		return NUMA_DIST_UNREACHABLE;
	return sc->node_distance[node];
}

task*sched_pick_locked(void){
	uint64_t map=sched_ready_map;
	cpu*current=cpu_get_current();
	sched_cpu*sc=sched_cpu_get(current);
	int current_nid=current?__atomic_load_n(&current->numa_nid,__ATOMIC_RELAXED):-1;
	/* While all cpus share a node every task is local, and the first one runs. */
	bool remote_nodes=sc&&current_nid>=0&&__atomic_load_n(&sched_remote_nodes,__ATOMIC_RELAXED);
	/*
	 * Keep local wakes favored without letting remote work starve: every
	 * eighth pick owes each priority one search for it. A wake target or a
	 * higher priority served in between leaves the search owed.
	 */
	if(remote_nodes&&!(++sc->picks&7U))sc->remote_due=UINT64_MAX;
	while(map){
		unsigned p=(unsigned)__builtin_ctzll(map);
		bool steal_remote=remote_nodes&&(sc->remote_due&(ULL(1)<<p));
		list*l=sched_ready[p].head;
		task*target;
		task*local=NULL,*remote=NULL;
		unsigned remote_distance=NUMA_DIST_UNREACHABLE;
		if((target=sched_wake_target_locked(sc,p,current)))
			return sched_take_locked(target);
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
				&&sched_handoff_eligible_locked(t,current)
				&&sched_task_eligible_locked(t,current)
			)){
				int node=t->node_nid;
				/* No other cpu can run a bound task, so it is local here. */
				if(!remote_nodes||t->bound_cpu||node==current_nid){
					if(!steal_remote)return sched_take_locked(t);
					if(!local)local=t;
					l=n;
					continue;
				}
				unsigned distance=sched_node_distance(sc,node);
				if(!remote||distance<remote_distance){
					remote=t;
					remote_distance=distance;
				}
			}
			l=n;
		}
		if(steal_remote)sc->remote_due&=~(ULL(1)<<p);
		// local is only kept on a pick that looks for remote work first
		if(remote)return sched_take_locked(remote);
		if(local)return sched_take_locked(local);
		// nothing usable at this priority, try the next one down
		map&=~BIT(p);
	}
	return NULL;
}

void sched_numa_topology_update(void){
	numa_topology_t*t=numa_topology_get();
	if(!t)return;
	size_t stride=(size_t)t->max_nid+1U;
	for(unsigned index=0;index<SCHED_MAX_CPUS;index++){
		sched_cpu*sc=&sched_cpus[index];
		int from=sc->owner?__atomic_load_n(
			&sc->owner->numa_nid,__ATOMIC_RELAXED
		):NUMA_NO_NODE;
		for(unsigned nid=0;nid<NUMA_MAX_NODES;nid++)
			sc->node_distance[nid]=from>=0&&nid<stride?
				t->distance[(size_t)from*stride+nid]:
				NUMA_DIST_REMOTE;
	}
	/* has_cpu keeps stopped cpus too, so tasks last queued there still count. */
	__atomic_store_n(&sched_remote_nodes,nodemask_weight(&t->has_cpu)>1,__ATOMIC_RELEASE);
	numa_topology_put(t);
}

void sched_check_stack(task*t){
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
		(int64_t)t->pid,t->name?:"(unnamed)",t->stack,
		got,(uint64_t)TASK_STACK_MAGIC,
		task_state_to_str(t->state,"?"),t->stack_len
	);
}

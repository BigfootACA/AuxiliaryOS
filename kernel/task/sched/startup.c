#include"sched-private.h"
#include<kernel/core/driver.h>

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
			(int64_t)t->pid,t->name?:"(unnamed)",
			task_state_to_str(t->state,"unknown"),
			t->priority,t->switches
		);
	}while((l=list_next(l)));
	log_verb("%"FMT_S" tasks total",n);
	sched_lock_release();
}

void sched_dump_waiters(void){
	list*l;
	unsigned waiting=0;
	sched_lock_acquire();
	log_emerg("blocked tasks:");
	for(l=list_first(sched_tasks);l;l=list_next(l)){
		container_val(t,l,task,all);
		if(t->is_idle)continue;
		if(t->waiting)waiting++;
		log_emerg(
			"  pid %"FMT_64" %-20s %-12s wait=%-28s wake_at=%"FMT_U64" cpu=%d",
			(int64_t)t->pid,t->name?:"(unnamed)",
			task_state_to_str(t->state,"unknown"),
			t->waiting&&t->waiting->name?t->waiting->name:"-",
			t->wake_at,t->oncpu?(int)t->oncpu->index:-1
		);
	}
	sched_lock_release();
	log_emerg("blocked tasks: %u waiting",waiting);
}

bool sched_cpu_ticks(size_t index, uint64_t *ticks)
{
	if (unlikely(!ticks) || index >= SCHED_MAX_CPUS ||
	    !__atomic_load_n(&sched_cpus[index].owner, __ATOMIC_ACQUIRE))
		return false;
	*ticks = __atomic_load_n(&sched_cpus[index].ticks, __ATOMIC_RELAXED);
	return true;
}

/*
 * Name the task a CPU last switched to, so a stall report points at the
 * work rather than only at the CPU number.
 */
bool sched_cpu_task_name(size_t index,char*buffer,size_t length)
{
	cpu*c;
	task*current;
	bool found=false;
	if(unlikely(!buffer)||!length||index>=SCHED_MAX_CPUS)return false;
	sched_lock_acquire();
	c=__atomic_load_n(&sched_cpus[index].owner,__ATOMIC_ACQUIRE);
	current=c?__atomic_load_n(&c->task,__ATOMIC_ACQUIRE):NULL;
	if(current){
		strlcpy(buffer,current->name?current->name:"(unnamed)",length);
		found=true;
	}
	sched_lock_release();
	return found;
}

void sched_account_busy(sched_cpu*sc,uint64_t now,bool busy){
	uint64_t at,total;
	__atomic_add_fetch(&sc->busy_seq,1,__ATOMIC_ACQ_REL);
	at=__atomic_load_n(&sc->busy_at,__ATOMIC_RELAXED);
	total=__atomic_load_n(&sc->busy_ms,__ATOMIC_RELAXED);
	if(at&&now>=at&&__atomic_load_n(&sc->busy,__ATOMIC_RELAXED))
		total+=now-at;
	__atomic_store_n(&sc->busy_ms,total,__ATOMIC_RELAXED);
	__atomic_store_n(&sc->busy_at,now,__ATOMIC_RELAXED);
	__atomic_store_n(&sc->busy,busy,__ATOMIC_RELAXED);
	__atomic_add_fetch(&sc->busy_seq,1,__ATOMIC_RELEASE);
}

bool sched_cpu_is_busy(size_t index){
	return index<SCHED_MAX_CPUS&&__atomic_load_n(&sched_cpus[index].busy,__ATOMIC_ACQUIRE);
}

bool sched_cpu_busy_time(size_t index,uint64_t*now,uint64_t*busy){
	sched_cpu*sc;
	uint64_t at,total,time;
	unsigned seq;
	bool running;
	if(!now||!busy||index>=SCHED_MAX_CPUS)return false;
	sc=&sched_cpus[index];
	if(!__atomic_load_n(&sc->owner,__ATOMIC_ACQUIRE))return false;
	for(unsigned retry=0;retry<16;retry++){
		seq=__atomic_load_n(&sc->busy_seq,__ATOMIC_ACQUIRE);
		if(seq&1)continue;
		at=__atomic_load_n(&sc->busy_at,__ATOMIC_RELAXED);
		total=__atomic_load_n(&sc->busy_ms,__ATOMIC_RELAXED);
		running=__atomic_load_n(&sc->busy,__ATOMIC_RELAXED);
		time=timer_read_milliseconds();
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		if(seq!=__atomic_load_n(&sc->busy_seq,__ATOMIC_RELAXED))continue;
		*now=time;
		*busy=total+(running&&at&&time>=at?time-at:0);
		return true;
	}
	return false;
}

int sched_init_cpu(void){
	char name[32];
	cpu*c;
	sched_cpu*sc;
	task*idle;
	if(unlikely(!(c=cpu_get_current())))RET(ENODEV);
	if(unlikely(!(sc=sched_cpu_get(c))))RET(ERANGE);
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
	sc->handoff_parked=false;
	__atomic_store_n(&c->task,idle,__ATOMIC_RELEASE);
	sched_lock_acquire();
	list_obj_add(&sched_tasks,&idle->all);
	sched_task_index_add_locked(idle);
	sched_lock_release();
	log_verb("cpu %"FMT_UN" idle task is pid 0",c->index);
	return 0;
}

void sched_start(void){
	int r;
	if(sched_is_enabled())return;
	if(irq_is_ready()){
		r=irq_register(SCHED_WAKE_SGI,sched_wake_ipi,NULL,"scheduler-wakeup");
		if(r==0||r==EEXIST){
			irq_enable(SCHED_WAKE_SGI);
			__atomic_store_n(&sched_ipi_ready,true,__ATOMIC_RELEASE);
		}
	}
	__atomic_store_n(&sched_enabled,true,__ATOMIC_RELEASE);
	/* Wake secondary cpus parked in secondary_main()'s wfe loop. */
	cpu_send();
	log_verb("scheduler enabled");
}

/*
 * Make one cpu look at its cross-cpu work. Before the scheduler an idle cpu
 * waits for an event; in the scheduler's idle loop it waits for an interrupt
 * once wakeup IPIs exist, which an event does not end.
 */
void sched_kick_cpu(unsigned int index){
	mem_barrier();
	if(index<64&&__atomic_load_n(&sched_ipi_ready,__ATOMIC_ACQUIRE)&&
		irq_send_ipi(SCHED_WAKE_SGI,ULL(1)<<index)==0)return;
	cpu_send();
}

noreturn void sched_idle_loop(void){
	cpu*c=cpu_get_current();
	uint64_t idle_bit;
	PANIC_IF(!c,"idle loop started on an unknown cpu");
	PANIC_IF(sched_init_cpu()!=0,"cannot create the idle task: %s",strerr);
	log_verb("cpu %"FMT_UN" entered the scheduler idle loop",c->index);
	/* The interrupt controller, timer and idle context are ready here. */
	arch_enable_exceptions();
	/* A CPU reaching its scheduler is a non-device condition some driver
	 * probes defer on (e.g. the PMU); retry those deferred devices. */
	device_schedule_deferred_probe();
	while(kernel_running){
		runnable_t*todo;
		uintn_t flags;
		sched_handoff_idle_checkpoint();
		// cross cpu work item handoff, kept for the cpu bring up code
		if(unlikely((todo=__atomic_exchange_n(&c->todo,NULL,__ATOMIC_ACQUIRE)))){
			todo(c);
		}
		/*
		 * arch_task_switch saves the scheduler's masked IRQ state in the
		 * idle context.  An idle context must enter both schedule() and
		 * WFI with IRQs enabled, otherwise a pending clockevent can never
		 * wake timed sleepers again.
		 */
		arch_local_irq_enable();
		schedule();
		flags=irq_save();
		__atomic_add_fetch(&sched_idle_count,1,__ATOMIC_RELEASE);
		idle_bit=c->index<64?ULL(1)<<c->index:0;
		if(idle_bit)__atomic_fetch_or(
			&sched_idle_mask,idle_bit,__ATOMIC_RELEASE
		);
		/* Pair runnable publication with the idle announcement. If another
		* idle CPU is already dispatching, wait for its follow-up event. */
		if((sched_cpu_has_ready_work(c)&&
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
		/*
		 * The idle announcement must be published with local IRQs masked, but
		 * the architectural timer cannot reliably wake a KVM WFI while
		 * PSTATE.I remains set. Restore IRQs before sleeping, then avoid the
		 * sleep altogether when an interrupt made work runnable meanwhile.
		 */
		irq_restore(flags);
		if(!sched_cpu_has_ready_work(c)&&!c->todo){
			/* A periodic clockevent wakes WFE for deadline processing. Only
			 * early boot platforms without one need to poll a deadline. */
			if(__atomic_load_n(
				&sched_next_wake,__ATOMIC_ACQUIRE
			)&&!clockevent_is_initialized())cpu_relax();
			else if(idle_bit&&__atomic_load_n(
				&sched_ipi_ready,__ATOMIC_ACQUIRE
			))cpu_wait_interrupt();
			else cpu_wait();
		}
		if(idle_bit)__atomic_fetch_and(
			&sched_idle_mask,~idle_bit,__ATOMIC_RELEASE
		);
		__atomic_sub_fetch(&sched_idle_count,1,__ATOMIC_RELEASE);
	}
	cpu_freeze();
}

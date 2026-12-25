#include"sched-private.h"
#include<kernel/core/driver.h>
#include<kernel/soc/cpufreq.h>
#include<kernel/ns/pid.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>
#include<kernel/security/commoncap.h>
#include<kernel/mm/vma.h>
#include<kernel/storage/block.h>
#include<kernel/task/perm.h>
#include"handoff-private.h"
#ifdef CONFIG_SELFTEST
#include<kernel/core/debugging.h>
#include<kernel/tests/selftest.h>
#endif
#include"../signal/signal-group.h"

static void ptrace_creds_locked(const task*caller,task_ptrace_creds*out){
	memzero(out,sizeof(*out));
	if(!caller)return;
	*out=(task_ptrace_creds){.uid=caller->uid,.euid=caller->euid,
		.gid=caller->gid,.egid=caller->egid,.tgid=caller->tgid,
		.instance=caller->instance,.mm_id=caller->mm?caller->mm->id:0,
		.effective=caller->cap_effective,.permitted=caller->cap_permitted,
		.role=caller->aux_role,.app=caller->aux_app,.valid=true};
	strlcpy(out->unit,caller->aux_role_unit,sizeof(out->unit));
	security_subject_capture(caller,&out->security);
}

void task_ptrace_creds_current(task_ptrace_creds*out){
	sched_lock_acquire();
	ptrace_creds_locked(task_current(),out);
	sched_lock_release();
}

static bool app_launcher(uint8_t app_role,const char*app_unit,uint8_t role,const char*unit){
	return app_role!=AUX_ROLE_NONE&&role==app_role&&
		(app_role!=AUX_ROLE_SERVICE||!strcmp(unit,app_unit));
}

bool task_app_reaches(const task*target,uint64_t app,uint8_t role,const char*unit){
	return !target->aux_app||app==target->aux_app||
		app_launcher(target->aux_app_role,target->aux_app_unit,role,unit);
}

bool task_app_reaches_current(const task*target){
	const task*cur=task_current();
	return !cur||task_app_reaches(target,cur->aux_app,cur->aux_role,cur->aux_role_unit);
}

void task_app_owner_current(task_app_owner*out){
	const task*cur=task_current();
	memzero(out,sizeof(*out));
	if(!cur||!cur->aux_app)return;
	out->app=cur->aux_app;
	out->role=cur->aux_app_role;
	strlcpy(out->unit,cur->aux_app_unit,sizeof(out->unit));
}

bool task_app_owner_admits(const task_app_owner*owner){
	const task*cur=task_current();
	return !cur||!owner->app||cur->aux_app==owner->app||
		app_launcher(owner->role,owner->unit,cur->aux_role,cur->aux_role_unit);
}

static bool ptrace_dac_as_locked(const task*target,task_ptrace_mode mode,const task_ptrace_creds*caller){
	uid_t uid;
	gid_t gid;
	bool privileged;
	bool ids_ok=true;
	unsigned base=(unsigned)mode&TASK_PTRACE_MODE_MASK;
	if(!target||!caller||!caller->valid)return false;
	if(base!=TASK_PTRACE_FSCREDS&&base!=TASK_PTRACE_REALCREDS&&
		base!=TASK_PTRACE_ATTACH_FSCREDS&&base!=TASK_PTRACE_ATTACH_REALCREDS)
		return false;
	if(base==TASK_PTRACE_FSCREDS||base==TASK_PTRACE_ATTACH_FSCREDS){
		if(caller->invalid&(PERM_CRED_UID_INVALID|PERM_CRED_GID_INVALID))
			ids_ok=false;
		uid=caller->euid;
		gid=caller->egid;
	}else{
		if(caller->invalid&(PERM_CRED_RUID_INVALID|PERM_CRED_RGID_INVALID))
			ids_ok=false;
		uid=caller->uid;
		gid=caller->gid;
	}
	privileged=(caller->effective&(1ULL<<NS_CAP_SYS_PTRACE))!=0;
	if((target->instance==caller->instance||target->tgid==caller->tgid)&&
		(!target->mm||target->mm->id==caller->mm_id))return true;
	if(target->aux_role!=AUX_ROLE_NONE&&
		!cred_is_full_admin(caller,NS_CAP_SYS_PTRACE)&&
		(caller->role!=target->aux_role||
		(target->aux_role==AUX_ROLE_SERVICE&&
		strcmp(caller->unit,target->aux_role_unit))))return false;
	if(!task_app_reaches(target,caller->app,caller->role,caller->unit))return false;
	if(!ids_ok||target->uid!=uid||target->euid!=uid||target->suid!=uid||
		target->gid!=gid||target->egid!=gid||target->sgid!=gid)
		return privileged;
	if(target->mm&&__atomic_load_n(&target->mm->nondumpable,__ATOMIC_ACQUIRE))
		return privileged;
	return true;
}

static bool ptrace_access_as_locked(const task*target,task_ptrace_mode mode,const task_ptrace_creds*caller){
	if(!ptrace_dac_as_locked(target,mode,caller))return false;
	if(target&&caller&&target->tgid==caller->tgid&&
		(!target->mm||target->mm->id==caller->mm_id))return true;
	unsigned base=(unsigned)mode&TASK_PTRACE_MODE_MASK;
	return (mode&TASK_PTRACE_NOAUDIT?
		security_ptrace_access_check_noaudit(target,(unsigned)mode,caller):
		security_ptrace_access_check(target,base,caller))==0;
}

static bool ptrace_may_access_locked(const task*target,task_ptrace_mode mode){
	task_ptrace_creds caller;
	ptrace_creds_locked(task_current(),&caller);
	return ptrace_access_as_locked(target,mode,&caller);
}

bool task_ptrace_may_access(const task*target,task_ptrace_mode mode){
	bool allowed;
	sched_lock_acquire();
	allowed=ptrace_may_access_locked(target,mode);
	sched_lock_release();
	return allowed;
}

int task_ptrace_mm_get(task*target,task_ptrace_mode mode,mm_struct**out){
	task_ptrace_creds caller;
	task_ptrace_creds_current(&caller);
	return task_ptrace_mm_get_as(target,mode,&caller,out);
}

int task_ptrace_mm_get_as(task*target,task_ptrace_mode mode,const task_ptrace_creds*caller,mm_struct**out){
	int result=0;
	if(!target||!out)return EINVAL;
	*out=NULL;
	sched_lock_acquire();
	if(!ptrace_access_as_locked(target,mode,caller))result=EACCES;
	else if(!target->mm||target->mm_releasing||!(*out=mm_ref(target->mm)))
		result=ESRCH;
	sched_lock_release();
	return result;
}

int task_ptrace_mm_environ_get(task*target,task_ptrace_mode mode,
	mm_struct**out,task_environment**environment){
	task_ptrace_creds caller;
	if(!out||!environment)return EINVAL;
	*out=NULL,*environment=NULL;
	task_ptrace_creds_current(&caller);
	sched_lock_acquire();
	if(!ptrace_access_as_locked(target,mode,&caller)){
		sched_lock_release();
		return EACCES;
	}
	if(!target->mm||target->mm_releasing||!(*out=mm_ref(target->mm))){
		sched_lock_release();
		return ESRCH;
	}
	*environment=task_environment_get(target->environ);
	sched_lock_release();
	return 0;
}

int task_ptrace_snapshot(task*target,task_ptrace_mode mode,
	task_ptrace_snapshot_data*out
){
	int result=ENODATA;
	if(!target||!out)return EINVAL;
	memzero(out,sizeof(*out));
	sched_lock_acquire();
	if(!ptrace_may_access_locked(target,mode))result=EACCES;
	else if(!target->mm||target->mm_releasing||
		!(out->mm=mm_ref(target->mm)))result=ESRCH;
	else if(target==task_current()&&target->trap_ctx){
		memcpy(&out->frame,target->trap_ctx,CPU_CONTEXT_FRAME_SIZE);
		result=0;
	}else if(target->oncpu)result=EBUSY;
	else if(target->scope==TASK_USER&&target->user_frame&&
		target->state!=TASK_ZOMBIE&&target->state!=TASK_DEAD){
		memcpy(&out->frame,target->user_frame,CPU_CONTEXT_FRAME_SIZE);
		result=0;
	}else result=ENODATA;
	if(!result){
		out->pid=target->pid;
		out->tgid=target->tgid;
		out->uid=target->euid;
		out->gid=target->egid;
		out->instance=target->instance;
		strlcpy(out->name,target->name?:"(unnamed)",sizeof(out->name));
	}
	sched_lock_release();
	if(result&&out->mm){
		mm_unref(out->mm);
		out->mm=NULL;
	}
	return result;
}

bool task_ptrace_snapshot_mm_valid(
	const task*target,const task_ptrace_snapshot_data*snapshot
){
	bool valid;
	if(!target||!snapshot||!snapshot->mm)return false;
	sched_lock_acquire();
	valid=target->mm==snapshot->mm&&!target->mm_releasing;
	sched_lock_release();
	return valid;
}

void task_ptrace_snapshot_release(task_ptrace_snapshot_data*snapshot){
	if(!snapshot)return;
	if(snapshot->mm)mm_unref(snapshot->mm);
	snapshot->mm=NULL;
}

void schedule(void){
	cpu*c;
	sched_cpu*sc;
	task*prev,*next;
	bool idle_dispatch=false;
	uintn_t switch_irq_flags;
	if(unlikely(!sched_is_enabled()))return;
	sched_wake_expired();
	prev=task_current();
	sched_cpu*current_sc=sched_cpu_get(cpu_get_current());
	if(prev&&prev->state!=TASK_RUNNING)blk_task_flush_plug(prev);
	cpu*binding=prev?__atomic_load_n(&prev->bound_cpu,__ATOMIC_ACQUIRE):NULL;
	bool same_cpu=!binding||binding==cpu_get_current();
	bool eligible=true;
	if(prev&&prev->state==TASK_RUNNING){
		sched_lock_acquire();
		eligible=sched_task_eligible_locked(prev,cpu_get_current());
		sched_lock_release();
	}
	if(!sched_cpu_has_ready_work(cpu_get_current())&&prev&&
		prev->state==TASK_RUNNING&&same_cpu&&eligible&&
		/* An exclusive CPU must not retain an unbound task through the
		 * no-ready-work shortcut.  It has to fall through and select idle. */
		(!current_sc||
			!__atomic_load_n(&current_sc->exclusive,__ATOMIC_ACQUIRE)||
			binding||prev->is_idle)&&
		!sched_handoff_pending()){
		prev->slice=TASK_SLICE_DEFAULT;
		prev->need_resched=false;
		if(!prev->is_idle&&timer_is_initialized()){
			static pid_t hog_pid;
			static uint64_t hog_since;
			static uint64_t hog_runtime;
			static unsigned hog_logs;
			uint64_t now=timer_read_milliseconds();
			uint64_t runtime=task_runtime_milliseconds(prev);
			if(prev->pid!=hog_pid){
				hog_pid=prev->pid;
				hog_since=now;
				hog_runtime=runtime;
			}else if(now-hog_since>=800U){
				/*
				 * This window is wall clock, and a task that blocks and
				 * wakes again lands back here without having run. Only
				 * report one whose cpu time grew with the window.
				 */
				uint64_t elapsed=now-hog_since;
				uint64_t used=runtime>hog_runtime?runtime-hog_runtime:0;
				if(used>=elapsed-elapsed/4U&&hog_logs<24U){
					hog_logs++;
					log_verbose(
						"sched-hog: pid=%d tgid=%d %s",
						(int)prev->pid,(int)prev->tgid,prev->name?prev->name:"?"
					);
				}
				hog_since=now;
				hog_runtime=runtime;
			}
		}
		return;
	}
	/*
	* Reaping releases address spaces and emits diagnostics. Under memory
	* pressure either operation can sleep and resume this task on another CPU,
	* so no per-CPU pointer may survive across the housekeeping calls above.
	*/
	switch_irq_flags=irq_save();
	if(unlikely(!(sc=sched_cpu_get((c=cpu_get_current()))))){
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
	PANIC_IF(prev->oncpu!=c,"CPU %"FMT_UN" task %"FMT_64" is owned by %p",c->index,(int64_t)prev->pid,prev->oncpu);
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
	sc->lock_held=true;
	next=sched_pick_locked();
	if(!next){
		// nothing else wants the cpu
		if(prev->state==TASK_RUNNING&&sched_handoff_eligible_locked(prev,c)&&
			sched_task_eligible_locked(prev,c)){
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
	PANIC_IF(next->oncpu&&next->oncpu!=c,"task %"FMT_64" is owned by another CPU",(int64_t)next->pid);
	next->oncpu=c;
	next->last_cpu=(int)c->index;
	next->slice=TASK_SLICE_DEFAULT;
	next->need_resched=false;
	next->switches++;
	sc->prev=prev;
	sc->next=next;
	sc->switching=true;
	/* IRQs stay masked until arch_task_switch saves prev's real state. */
	sc->lock_held=false;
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
	/* Locks and irq_save sections belong to a task, not to the CPU it leaves. */
	prev->atomic_depth=c->atomic_depth;
	prev->spinlock_depth=c->spinlock_depth;
	prev->irq_save_depth=c->irq_save_depth;
	c->stack_next_limit=next->stack?:c->stack_virt_mem;
	arch_task_switch(&prev->ctx,&next->ctx,switch_irq_flags,sc);
}

void sched_tick(void){
	task*t;
	sched_cpu*sc;
	if(unlikely(!sched_is_enabled()))return;
	sched_handoff_tick();
	if(unlikely(!(sc=sched_cpu_get(cpu_get_current()))))return;
	sc->ticks++;
	perf_tick();
	/* A CPU's first scheduler tick is the non-device condition the PMU probe
	 * gates on; retry deferred devices when it becomes available. */
	if(sc->ticks==1)device_schedule_deferred_probe();
	if(unlikely(!(t=task_current())))return;
#ifdef CONFIG_SELFTEST
	if(unlikely(selftest_watchdog_expired())){
		cpu*c=cpu_get_current();
		if(!sched_lock_held())sched_dump_waiters();
		if(c&&c->irq_frame)stack_backtrace_context_print(LOG_EMERG,c->irq_frame,0);
		panic("selftest watchdog: %s (pid %"FMT_64") stalled",
			t->name?t->name:"(unnamed)",(int64_t)t->pid);
	}
#endif
	sched_account_busy(sc,timer_read_milliseconds(),!t->is_idle);
	if(!t->is_idle)cpufreq_sched_update(sc->owner);
	if(t->slice>0)t->slice--;
	if(t->slice==0)t->need_resched=true;
}

void sched_request_resched(void){
	task*t=task_current();
	if(t&&!t->is_idle)t->need_resched=true;
}

int task_start(task*t){
	return task_start_forked(t,NULL);
}

int task_start_forked(task*t,task*parent){
	// under sched_lock
	static uint64_t started;
	task*cur=task_current();
	pid_t pid;
	int priority;
	char name[64];
	if(unlikely(!t))RET(EINVAL);
	if(unlikely(!t->stack||!t->entrypoint))RET(EINVAL);
	sched_lock_acquire();
	if(!sched_handoff_start_allowed_locked()){
		sched_lock_release();
		return EBUSY;
	}
	if(unlikely(
		t->state!=TASK_NEW||t->queue_kind!=TASK_QUEUE_NONE||
		t->node.prev||t->node.next||t->all.prev||t->all.next
	)){
		sched_lock_release();
		RET(EBUSY);
	}
	/*
	* A thread that execve or the end of its process is ending adds no other
	* to it: whoever ends them has looked for them already, and would miss it.
	*/
	if(unlikely(
		cur&&t->tgid!=t->pid&&t->tgid==cur->tgid&&
		(cur->exit_thread_only||cur->group_killed)
	)){
		sched_lock_release();
		RET(EINTR);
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
	t->start_seq=++started;
	list_obj_add(&sched_tasks,&t->all);
	sched_task_index_add_locked(t);
	signal_fork_commit_locked(parent,t);
	if(t->mm&&t->mm->reclaiming){
		/* Join an in-flight address-space pin without becoming runnable. */
		t->state=TASK_READY;
		t->mm_reclaiming=true;
		t->reclaim_was_ready=true;
	}else sched_enqueue_locked(t);
	sched_lock_release();
	log_verbose("queued task %"FMT_64" (%s) at priority %d",(int64_t)pid,name,priority);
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

int task_set_nice(task*t,int nice_value){
	bool queued;
	int priority;
	if(unlikely(!t||nice_value<-20||nice_value>19))RET(EINVAL);
	if(unlikely(t->is_idle))RET(EPERM);
	int error=security_task_setnice(t,nice_value);
	if(error)return error;
	priority=((nice_value+20)*32)/40;
	if(priority>TASK_PRIORITY_LOWEST)priority=TASK_PRIORITY_LOWEST;
	sched_lock_acquire();
	queued=t->state==TASK_READY&&t->queue_kind==TASK_QUEUE_READY&&
		!t->mm_reclaiming;
	if(queued)sched_dequeue_locked(t);
	t->nice_value=nice_value;
	t->priority=priority;
	if(queued)sched_enqueue_locked(t);
	sched_lock_release();
	return 0;
}

int task_get_nice(task*t,int*out){
	if(unlikely(!t||!out))RET(EINVAL);
	sched_lock_acquire();
	if(unlikely(t->state==TASK_DEAD)){
		sched_lock_release();
		RET(ESRCH);
	}
	*out=t->nice_value;
	sched_lock_release();
	return 0;
}

static uint64_t task_runtime_locked(task*t,uint64_t now){
	uint64_t runtime,started;
	task_state state;
	cpu*oncpu;
	if(!t)return 0;
	state=__atomic_load_n(&t->state,__ATOMIC_ACQUIRE);
	if(state==TASK_DEAD)return 0;
	runtime=__atomic_load_n(&t->runtime_ms,__ATOMIC_RELAXED);
	started=__atomic_load_n(&t->run_started_ms,__ATOMIC_RELAXED);
	oncpu=__atomic_load_n(&t->oncpu,__ATOMIC_ACQUIRE);
	if(oncpu&&started&&now>=started)runtime+=now-started;
	return runtime;
}

uint64_t task_runtime_milliseconds(task*t){
	uint64_t result,now=timer_is_initialized()?timer_read_milliseconds():0;
	if(!t)return 0;
	sched_lock_acquire();
	result=task_runtime_locked(t,now);
	sched_lock_release();
	return result;
}

uint64_t task_group_runtime_milliseconds(pid_t tgid){
	task*target;
	uint64_t total=0;
	if(tgid<=0||!(target=task_find_get(tgid)))return 0;
	if(target->group){
		task_group*group=target->group;
		uintn_t flags=spinlock_lock_irqsave(&group->lock);
		uint64_t now=timer_is_initialized()?timer_read_milliseconds():0;
		list*node;
		total=group->runtime_ms;
		for(node=list_first(group->members.head);node;node=list_next(node)){
			container_val(member,node,task,group_node);
			if(member->state!=TASK_DEAD&&!member->group_runtime_accounted)
				total+=task_runtime_locked(member,now);
		}
		spinlock_unlock_irqrestore(&group->lock,flags);
	}
	task_put(target);
	return total;
}

void task_group_cputime_milliseconds(
	task*target,uint64_t*utime_ms,uint64_t*stime_ms
){
	if(utime_ms)*utime_ms=0;
	if(stime_ms)*stime_ms=0;
	if(!target||!target->group)return;
	task_group*group=target->group;
	uintn_t flags=spinlock_lock_irqsave(&group->lock);
	uint64_t now=timer_is_initialized()?timer_read_milliseconds():0;
	uint64_t total=group->runtime_ms;
	list*node;
	for(node=list_first(group->members.head);node;node=list_next(node)){
		container_val(member,node,task,group_node);
		if(member->state!=TASK_DEAD&&!member->group_runtime_accounted)
			total+=task_runtime_locked(member,now);
	}
	spinlock_unlock_irqrestore(&group->lock,flags);
	if(utime_ms)*utime_ms=total;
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
	sched_reap_note_locked(t);
	sched_lock_release();
	return 0;
}

int task_set_pgid(task*t,pid_t pgid,uint32_t ns_pgid){
	task*cur=task_current();
	bool found=false;
	list*l;
	if(unlikely(!t||pgid<0))RET(EINVAL);
	if(unlikely(!cur))RET(ESRCH);
	if(unlikely(t!=cur&&t->ppid!=cur->pid))RET(EPERM);
	if(pgid==0)pgid=t->pid;
	int error=security_task_setpgid(t,(uint32_t)pgid);
	if(error)return error;
	sched_lock_acquire();
	if(unlikely(t->sid!=cur->sid)||unlikely(t->sid==t->pid)){
		sched_lock_release();
		RET(EPERM);
	}
	if(pgid!=t->pid&&(l=list_first(sched_tasks)))do{
		container_val(c,l,task,all);
		if(c->pgid!=pgid||c->sid!=t->sid||c->state==TASK_DEAD)continue;
		found=true;
		break;
	}while((l=list_next(l)));
	if(pgid!=t->pid&&!found){
		sched_lock_release();
		RET(EPERM);
	}
	t->pgid=pgid;
	t->ns_pgid=ns_pgid;
	sched_lock_release();
	// waits for a group look again at which children are in it
	wait_queue_wake_all(&task_child_wait);
	return 0;
}

int task_set_sid(task*t){
	pid_namespace*ns;
	if(unlikely(!t))RET(EINVAL);
	ns=pid_ns_active_get(t);
	sched_lock_acquire();
	if(unlikely(t->pgid==t->pid)){
		sched_lock_release();
		pid_ns_put(ns);
		RET(EPERM);
	}
	t->sid=t->pid;
	t->pgid=t->pid;
	t->ns_sid=task_tgid_nr(t,ns);
	t->ns_pgid=t->ns_sid;
	sched_lock_release();
	// a wait for its old group may have no child left
	wait_queue_wake_all(&task_child_wait);
	pid_ns_put(ns);
	return 0;
}

// continues each thread of the process of t that has stopped, and tells of it once
int task_continue(task*t){
	task*leader;
	bool woken=false;
	uint32_t seq=0;
	list*l;
	if(unlikely(!t))RET(EINVAL);
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(m,l,task,all);
		if(m->tgid!=t->tgid)continue;
		if(m->state!=TASK_STOPPED){
			m->stop_cancel=true;
			continue;
		}
		m->stop_cancel=false;
		sched_enqueue_wake_locked(m);
		woken=true;
	}while((l=list_next(l)));
	leader=group_leader_locked(t);
	if(woken){
		leader->stop_unreported=false;
		leader->continued_unreported=true;
		seq=++leader->change_seq;
		if(!task_get(leader))leader=NULL;
	}
	sched_lock_release();
	if(!woken)return 0;
	sched_notify();
	if(leader)task_child_paused(leader,CLD_CONTINUED,SIGCONT,seq);
	task_put(leader);
	return 0;
}

void task_cancel_continue(task*t){
	list*l;
	if(unlikely(!t))return;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(m,l,task,all);
		if(m->tgid==t->tgid)m->stop_cancel=false;
	}while((l=list_next(l)));
	sched_lock_release();
}

void task_stop_current(int sig){
	task*t=task_current(),*leader;
	uint32_t seq;
	if(unlikely(!t||t->is_idle))return;
	sched_lock_acquire();
	if(t->stop_cancel){
		t->stop_cancel=false;
		sched_lock_release();
		return;
	}
	t->stop_signal=sig;
	leader=group_leader_locked(t);
	leader->stop_unreported=true;
	leader->continued_unreported=false;
	seq=++leader->change_seq;
	if(!task_get(leader))leader=NULL;
	t->state=TASK_STOPPED;
	sched_lock_release();
	if(leader)task_child_paused(leader,CLD_STOPPED,sig,seq);
	task_put(leader);
	schedule();
}

int task_wake(task*t){
	bool woken=false;
	if(unlikely(!t))RET(EINVAL);
	sched_lock_acquire();
	switch(t->state){
		case TASK_SLEEP:
		case TASK_UNINTERRUPT:
			wait_queue_remove_task_locked(t);
			sched_enqueue_wake_locked(t);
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
		t->voluntary_switches++;
		t->slice=TASK_SLICE_DEFAULT;
		t->need_resched=false;
	}
	schedule();
}

void task_yield_if_safe(void){
	cpu*c;

	if(!sched_is_enabled())return;
	c=cpu_get_current();
	if(c&&task_current()&&!c->atomic_depth&&!c->irq_frame&&irq_enabled())task_yield();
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
	/* A machine handoff freezes timed sleepers at this boundary too. */
	if(sched_handoff_requested_locked(t)){
		sched_lock_release();
		sched_handoff_checkpoint();
		return;
	}
	// wake_at is also the "sleeping on time" flag, so never store zero
	t->wake_at=timer_deadline(timer_read_milliseconds(),ms);
	if(unlikely(t->wake_at==0))t->wake_at=1;
	t->state=TASK_SLEEP;
	t->handoff_waitable=true;
	sched_timed_add_locked(t);
	sched_lock_release();
	schedule();
	sched_lock_acquire();
	t->handoff_waitable=false;
	sched_lock_release();
	sched_handoff_checkpoint();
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
	deadline=timer_deadline(timer_read_milliseconds(),ms);
	for(;;){
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline)return 0;
		sched_lock_acquire();
		if(signal_pending(t)){
			sched_lock_release();
			RET(EINTR);
		}
		if(sched_handoff_requested_locked(t)){
			sched_lock_release();
			sched_handoff_checkpoint();
			continue;
		}
		t->wake_at=deadline?:1;
		t->state=TASK_SLEEP;
		t->handoff_waitable=true;
		sched_timed_add_locked(t);
		sched_lock_release();
		schedule();
		sched_lock_acquire();
		t->handoff_waitable=false;
		sched_lock_release();
		sched_handoff_checkpoint();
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
	if(sched_handoff_requested_locked(t)){
		sched_lock_release();
		sched_handoff_checkpoint();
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
	t->handoff_waitable=true;
	sched_timed_add_locked(t);
	sched_lock_release();
	schedule();
	sched_lock_acquire();
	t->handoff_waitable=false;
	sched_lock_release();
	sched_handoff_checkpoint();
}

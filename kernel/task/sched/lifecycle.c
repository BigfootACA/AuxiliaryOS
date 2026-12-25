#include"sched-private.h"
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/task/cgroup.h>
#include<kernel/task/pidfd.h>
#include<kernel/task/fs.h>
#include<kernel/task/fd.h>
#include<kernel/ns/pid.h>
#include"handoff-private.h"
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/memory.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/security/seccomp.h>
#include<kernel/task/perm.h>
#include<kernel/task/wait-event.h>
#include"../signal/signal-group.h"
#ifdef CONFIG_SCHED_SELFTEST
#include"autoreap-test.h"
#include"pause-test.h"
#include"exec-test.h"
#endif

static unsigned task_maps_rows_live;
#define TASK_MAP_ROWS_MAX 65536U

#define TASK_PID_HASH_BITS 10U
#define TASK_PID_HASH_SIZE (1U<<TASK_PID_HASH_BITS)
static list_queue task_pid_hash[TASK_PID_HASH_SIZE];

static unsigned task_pid_hash_bucket(pid_t pid){
	uint32_t value=(uint32_t)pid*2654435761U;
	return value>>(32U-TASK_PID_HASH_BITS);
}

void sched_task_index_add_locked(task*t){
	if(!t||t->pid<=0)return;
	list_queue_push(&task_pid_hash[task_pid_hash_bucket(t->pid)],&t->pid_hash);
}

void sched_task_index_remove_locked(task*t){
	list_queue*bucket;
	if(!t||t->pid<=0)return;
	bucket=&task_pid_hash[task_pid_hash_bucket(t->pid)];
	if(t->pid_hash.prev||t->pid_hash.next||bucket->head==&t->pid_hash)
		list_queue_remove(bucket,&t->pid_hash);
}

static task*task_find_locked(pid_t pid){
	list*l;
	if(unlikely(pid<=0))return NULL;
	if((l=list_first(task_pid_hash[task_pid_hash_bucket(pid)].head)))do{
		container_val(t,l,task,pid_hash);
		if(t->pid==pid)return t;
	}while((l=list_next(l)));
	return NULL;
}

bool perm_cred_lookup_pid(pid_t pid,uint64_t start_ns,perm_cred*cred){
	task*t;
	bool found=false;
	if(!cred||pid<=0)return false;
	if(!(t=task_find_start(pid,start_ns)))return false;
	sched_lock_acquire();
	if(t->mm&&t->state<TASK_ZOMBIE){
		perm_cred_task(cred,t);
		found=true;
	}
	sched_lock_release();
	task_put(t);
	return found;
}

static void task_reap_locked(task*t){
	if(!t)return;
	sched_task_index_remove_locked(t);
	list_obj_strip(&sched_tasks,&t->all);
	t->reaped=true;
	if(likely(__atomic_load_n(&sched_zombie_count,__ATOMIC_RELAXED)>0))
		__atomic_sub_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
	task_group_reap(t);
}

bool perm_cred_lookup(pid_t pid,uint64_t start_ns,perm_cred*cred,task_ptrace_creds*ptrace){
	task*t;
	bool found=false;
	if(!cred||pid<=0)return false;
	memzero(cred,sizeof(*cred));
	if(!(t=task_find_start(pid,start_ns)))return false;
	sched_lock_acquire();
	if(t->mm&&t->state<TASK_ZOMBIE){
		perm_cred_task(cred,t);
		cred->generation=t->generation;
		if(ptrace){
			*ptrace=(task_ptrace_creds){.uid=t->uid,.euid=t->euid,.gid=t->gid,.egid=t->egid,
				.tgid=t->tgid,.instance=t->instance,.mm_id=t->mm->id,.effective=t->cap_effective,
				.permitted=t->cap_permitted,.role=t->aux_role,.valid=true};
			strlcpy(ptrace->unit,t->aux_role_unit,sizeof(ptrace->unit));
		}
		found=true;
	}
	sched_lock_release();
	task_put(t);
	return found;
}

size_t task_thread_count(const task*t){
	size_t count=0;
	if(!t)return 0;
	sched_lock_acquire();
	count=task_group_member_count(t);
	sched_lock_release();
	return count;
}

bool task_same_thread_group(const task*a,const task*b){
	bool same=false;
	if(!a||!b)return false;
	sched_lock_acquire();
	same=a->tgid==b->tgid;
	sched_lock_release();
	return same;
}

struct mm_struct*task_mm_ref(task*t){
	struct mm_struct*mm=NULL;
	if(unlikely(!t))return NULL;
	sched_lock_acquire();
	if(t->mm&&!t->mm_releasing)mm=mm_ref(t->mm);
	sched_lock_release();
	return mm;
}

int task_maps_snapshot_mm(
	mm_struct*mm,task_map_record**out,size_t*count,uint64_t*generation
){
	file**files=NULL;
	task_map_record*rows=NULL;
	size_t capacity=0,n=0;
	list*l;
	if(unlikely(!out||!count||!generation))RET(EINVAL);
	*out=NULL,*count=0,*generation=0;
	if(!mm)return 0;
	for(;;){
		size_t wanted=0;
		spinlock_lock(&mm->lock);
		if((l=list_first(mm->areas)))do wanted++;while((l=list_next(l)));
		if(wanted>TASK_MAP_ROWS_MAX){
			spinlock_unlock(&mm->lock);
			kvfree(rows);
			kvfree(files);
			RET(E2BIG);
		}
		if(wanted<=capacity||!wanted){
			n=0;
			if((l=list_first(mm->areas)))do{
				container_val(area,l,vm_area,node);
				rows[n]=(task_map_record){
					.start=area->start,.end=area->end,
					.prot=area->prot,.flags=area->flags,
					.offset=area->offset,
					.brk_start=mm->brk_start,.brk_end=mm->brk_end,
					.start_stack=mm->start_stack,
				};
				files[n]=area->backing?file_ref(area->backing):NULL;
				n++;
			}while((l=list_next(l)));
			*generation=mm->map_generation;
			spinlock_unlock(&mm->lock);
			break;
		}
		spinlock_unlock(&mm->lock);
		kvfree(rows);
		kvfree(files);
		capacity=wanted+8U;
		rows=kvmalloc(capacity*sizeof(*rows));
		files=kvmalloc(capacity*sizeof(*files));
		if(!rows||!files){
			kvfree(rows);
			kvfree(files);
			RET(ENOMEM);
		}
	}
	for(size_t i=0;i<n;i++){
		if(!files[i])continue;
		rows[i].dev=files[i]->fs?files[i]->fs->dev:0;
		rows[i].ino=files[i]->ino;
		file_get_path(files[i],rows[i].path,sizeof(rows[i].path));
		file_unref(files[i]);
	}
	kvfree(files);
	*out=rows,*count=n;
	if(rows)__atomic_add_fetch(&task_maps_rows_live,1,__ATOMIC_RELAXED);
	return 0;
}

void task_maps_rows_free(task_map_record*rows){
	if(!rows)return;
	__atomic_sub_fetch(&task_maps_rows_live,1,__ATOMIC_RELAXED);
	kvfree(rows);
}

unsigned task_maps_rows_outstanding(void){
	return __atomic_load_n(&task_maps_rows_live,__ATOMIC_RELAXED);
}

int task_maps_snapshot(
	task*t,task_map_record**out,size_t*count,uint64_t*generation
){
	mm_struct*mm;
	int r;
	if(unlikely(!(mm=task_mm_ref(t))))return 0;
	r=task_maps_snapshot_mm(mm,out,count,generation);
	mm_unref(mm);
	return r;
}

// the process leader of tgid, a live one, sched_lock held
static task*live_leader_locked(pid_t tgid){
	list*l;
	if(tgid<=0)return NULL;
	if((l=list_first(sched_tasks)))do{
		container_val(c,l,task,all);
		if(c->pid!=tgid||c->tgid!=tgid)continue;
		return c->state==TASK_ZOMBIE||c->state==TASK_DEAD?NULL:c;
	}while((l=list_next(l)));
	return NULL;
}

/*
 * Who the orphans of t go to, sched_lock held: the nearest ancestor that
 * asked to be their subreaper, else init; 0 when there is no init to take
 * them, and then the kernel reaps them itself.
 */
static task*orphan_heir_locked(task*t,pid_namespace*ns){
	task*up;
	task*reaper=NULL;
	unsigned depth=0;
	for(pid_t p=t->ppid;p>1&&depth<64;p=up->ppid,depth++){
		if(!(up=live_leader_locked(p)))break;
		if(ns&&!task_tgid_nr(up,ns))break;
		if(up->child_subreaper)return up;
	}
	if(ns){
		list*l;
		if((l=list_first(sched_tasks)))do{
			container_val(c,l,task,all);
			if(c->state==TASK_ZOMBIE||c->state==TASK_DEAD)continue;
			if(task_tgid_nr(c,ns)!=1)continue;
			reaper=c;
			break;
		}while((l=list_next(l)));
		if(reaper&&reaper!=t)return reaper;
	}
	if(ns&&ns->level>0)return NULL;
	return t->tgid!=1?live_leader_locked(1):NULL;
}

static bool task_group_alive_locked(task*leader);

#define GROUP_KILL_BATCH 64

/*
 * PID 1 has gone. Stop allocation first, then kill every task that still
 * has a number in the namespace, including tasks active in its children.
 * They are detached so the kernel reaps them instead of handing zombies
 * to a parent outside the dead namespace.
 */
static void task_zap_pid_namespace(task*init,pid_namespace*ns){
	task*kills[GROUP_KILL_BATCH];
	list*l;
	size_t i,n,members;
	pid_ns_set_dying(ns);
	for(;;){
		n=members=0;
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			container_val(c,l,task,all);
			if(c==init||c->state==TASK_DEAD||!task_pid_nr(c,ns))continue;
			members++;
			c->detached=true;
			sched_reap_note_locked(c);
			if((c->state==TASK_ZOMBIE&&!c->oncpu)||!task_get(c))continue;
			kills[n++]=c;
		}while(n<GROUP_KILL_BATCH&&(l=list_next(l)));
		sched_lock_release();
		for(i=0;i<n;i++){
			(void)signal_send(kills[i],SIGKILL,SI_KERNEL,0);
			task_put(kills[i]);
		}
		if(!members)break;
		task_msleep(1);
	}
	sched_notify();
}

bool task_is_single_threaded(task*self){
	list*l;
	bool single=true;
	if(!self)return false;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t==self||t->tgid!=self->tgid)continue;
		if(t->state!=TASK_ZOMBIE&&t->state!=TASK_DEAD){
			single=false;
			break;
		}
	}while((l=list_next(l)));
	sched_lock_release();
	return single;
}

// t's process's leader, ended or not, sched_lock held: t itself when there is none to find
task*group_leader_locked(task*t){
	list*l;
	if(t->pid==t->tgid)return t;
	if((l=list_first(sched_tasks)))do{
		container_val(x,l,task,all);
		if(x->pid==t->tgid)return x;
	}while((l=list_next(l)));
	return t;
}

#ifdef CONFIG_SCHED_SELFTEST
static autoreap_test_hook autoreap_test;
static void*autoreap_test_context;

void autoreap_test_set_hook(autoreap_test_hook hook,void*context){
	if(hook)autoreap_test_context=context;
	__atomic_store_n(&autoreap_test,hook,__ATOMIC_RELEASE);
}

static void autoreap_test_notify(pid_t parent){
	autoreap_test_hook hook=__atomic_load_n(&autoreap_test,__ATOMIC_ACQUIRE);
	if(hook)hook(task_current(),parent,autoreap_test_context);
}
#else
#define autoreap_test_notify(parent) do{}while(0)
#endif

#define AUTOREAP_ASKS 8

// asks what process pid does with children that end: returns it, to be put, sched_lock not held
static task*autoreap_ask(pid_t pid,signal_autoreap*answer){
	task*parent=pid>0?task_find_get(pid):NULL;
	signal_autoreap_ask(parent,answer);
	autoreap_test_notify(pid);
	return parent;
}

// whether that is still so, sched_lock held: another thread of it may be pid now, after an exec
static bool autoreap_holds_locked(const task*parent,pid_t pid,const signal_autoreap*answer){
	return !parent||(parent->pid==pid&&signal_autoreap_holds(parent,answer));
}

/*
 * Whether to go by an answer about pid, counted in asks, sched_lock held. One
 * that no longer holds is asked for again, but not without end: a parent that
 * keeps changing its action must not keep a child from ending. The last
 * answer was true while the child ended, as if the change came just after.
 */
static bool autoreap_settled_locked(const task*parent,pid_t pid,const signal_autoreap*answer,unsigned*asks){
	return autoreap_holds_locked(parent,pid,answer)||++*asks>=AUTOREAP_ASKS;
}

static void autoreap_done(task*parent,signal_autoreap*answer){
	signal_autoreap_done(answer);
	task_put(parent);
}

// leaves an ended process to the reaper, no longer the child of one that would wait, sched_lock held
static void task_autoreap_locked(task*leader){
	leader->ppid=0;
	leader->ns_ppid=0;
	leader->detached=true;
	sched_reap_note_locked(leader);
}

static int task_wait_status_locked(task*t,int*code);

// the si_status of a wait status
static int task_wait_info_status(int status){
	return (status&0x7f)?(status&0x7f):((status>>8)&0xff);
}

// a process that ended, and whom it is told to: as it was then, for it may be reaped before that
typedef struct child_end{
	task*child;
	pid_t parent;
	int code,status;
	uint32_t seq;
	// what it is told by: one cloned with no exit signal ends without a word
	int signal;
	// some process or kernel thread ended, which the kernel may wait for without being its parent
	bool wake;
}child_end;

/*
 * The signal the end of leader is told by, 0 for none: the one it was cloned
 * with, as long as its parent still runs the program that asked for it. Any
 * other has not agreed to it. sched_lock held.
 */
static int child_end_signal_locked(task*leader){
	int sig=leader->parent_exit_signal;
	task*parent;
	if(sig==SIGCHLD)return sig;
	parent=task_find_locked(leader->ppid);
	return parent&&parent->exec_id!=leader->parent_exec_id?SIGCHLD:MAX(sig,0);
}

// takes a reference to leader, unless another end is there to be told already, sched_lock held
static void child_end_note_locked(child_end*end,task*leader){
	end->wake=true;
	if(end->child||!leader->signals||leader->ppid<=0||!task_get(leader))return;
	end->child=leader;
	end->parent=leader->ppid;
	end->seq=++leader->change_seq;
	end->status=task_wait_info_status(task_wait_status_locked(leader,&end->code));
	end->signal=child_end_signal_locked(leader);
}

/*
 * sig for change seq of a child, which is not sent once another came after
 * it. The lock keeps that one from being told first, taken before all others.
 * An end is for the process of number to, which the child has no more once it
 * was reaped for it; another it is handed to is told of it by itself. With no
 * such number it is a stop or continue, for the parent the child has by now,
 * if that wants to hear of them.
 */
static void child_change_tell(task*child,pid_t to,int sig,int code,int status,uint32_t seq){
	static spinlock lock=spinlock_initiator;
	task*parent;
	pid_t pid=0;
	spinlock_lock(&lock);
	sched_lock_acquire();
	if(child->change_seq==seq)pid=to?to:child->ppid;
	sched_lock_release();
	parent=pid>0?task_find_get(pid):NULL;
	if(parent&&(to||signal_child_stops_wanted(parent)))signal_send_child(parent,child,sig,code,status);
	spinlock_unlock(&lock);
	task_put(parent);
}

/*
 * The signal for a handler, and a wake for a parent blocked in wait4. Every
 * waiting parent shares the one queue and looks again for its own children.
 */
static void child_end_tell(child_end*end){
	if(end->child&&end->signal)
		child_change_tell(end->child,end->parent,end->signal,end->code,end->status,end->seq);
	if(end->wake)wait_queue_wake_all(&task_child_wait);
	if(end->child)task_put(end->child);
}

/*
 * The zombies just handed to pid: reaped when it does not want its children,
 * else left to it. It is told of the first, as one SIGCHLD is all it can have
 * pending, whichever of the two they are.
 */
static void task_settle_orphans(pid_t pid){
	child_end end={0};
	signal_autoreap autoreap;
	unsigned asks=0;
	bool settled;
	task*heir;
	list*l;
	do{
		heir=autoreap_ask(pid,&autoreap);
		sched_lock_acquire();
		settled=autoreap_settled_locked(heir,pid,&autoreap,&asks);
		if(settled&&(l=list_first(sched_tasks)))do{
			container_val(c,l,task,all);
			if(!c->handed_over||c->ppid!=pid)continue;
			c->handed_over=false;
			// one that still runs other threads is settled as the last of them ends
			if(task_group_alive_locked(c))continue;
			child_end_note_locked(&end,c);
			if(autoreap.reaped&&!c->detached)task_autoreap_locked(c);
		}while((l=list_next(l)));
		sched_lock_release();
		autoreap_done(heir,&autoreap);
	}while(!settled);
	child_end_tell(&end);
}

/*
 * The thread of process tgid that takes on children: its first, or another one
 * still running if that ended. sched_lock held.
 */
static pid_t task_adopter_locked(pid_t tgid){
	pid_t pid=0;
	list*l;
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->tgid!=tgid||t->state==TASK_ZOMBIE||t->state==TASK_DEAD)continue;
		if(!pid||t->pid==tgid)pid=t->pid;
	}while((l=list_next(l)));
	return pid;
}

/*
 * The children that thread t of a process has as its own go to one still
 * running as t ends. Returns whether there were any, sched_lock held.
 */
static bool task_leave_children_locked(task*t){
	pid_t to=0;
	list*l;
	if((l=list_first(sched_tasks)))do{
		container_val(c,l,task,all);
		if(c->tgid==t->tgid||c->ppid!=t->tgid||c->parent_thread!=t->pid)continue;
		if(!to&&!(to=task_adopter_locked(t->tgid)))break;
		c->parent_thread=to;
	}while((l=list_next(l)));
	return to!=0;
}

static noreturn void task_exit_common(int code,int sig){
	task*t=task_current();
	// who t is the child of, and what it is told when t is the last of its process
	pid_t parent_pid;
	child_end end={0};
	signal_autoreap autoreap;
	unsigned asks=0;
	task*asked;
	// whom to tell of children that ended before t, all t's heir
	pid_t tell_heir=0;
	task*deaths[32];
	int death_signals[ARRAY_SIZE(deaths)];
	bool deaths_due=false,moved=false;
	mm_struct*mm;
	fd_table*files;
	fs_context*fs;
	list*l;
	pid_namespace*active;
	uintn_t flags;
	PANIC_IF(!t,"task_exit() called without a current task");
	PANIC_IF(t->is_idle,"the idle task must never exit");
	active=pid_ns_active_get(t);
	sched_lock_acquire();
	if(t->signals){
		flags=spinlock_lock_irqsave(&t->signals->lock);
		t->exiting=true;
		spinlock_unlock_irqrestore(&t->signals->lock,flags);
	}else t->exiting=true;
	sched_lock_release();
	task_notify(TASK_EVENT_EXIT,t);
	sched_lock_acquire();
	t->generation++;
	sched_lock_release();
	sched_handoff_task_exit(t);
	log_verbose(
		"task %"FMT_64" (%s) exited with code %d",
		(int64_t)t->pid,t->name?:"(unnamed)",code
	);
	sched_check_stack(t);
	/* Linux clears and wakes this address before the task drops its mm. */
	futex_task_exit(t);
	/* A new getty must be able to acquire a tty after this session ends. */
	if(t->pid==t->tgid&&t->tgid==t->sid)tty_release_session(t->sid);
	perf_task_exit(t);
	exec_task_release(t);
	/*
	 * Descriptors and the working directory belong to process execution, not
	 * to its waitable zombie. Detach both first so callbacks cannot recover a
	 * half-released table through the current task. Driver close callbacks may
	 * block, so they must run while this task is still schedulable and without
	 * sched_lock held.
	 */
	files=t->files;
	t->files=NULL;
	/*
	 * Detach the filesystem context from the current task before its
	 * working directory can be released through another sharing task.
	 */
	spinlock_lock(&t->context_lock);
	fs=t->fs;
	t->fs=NULL;
	spinlock_unlock(&t->context_lock);
	if(files)fdtable_unref(files);
	fs_context_put(fs);
	// no longer what keeps its control group populated
	cgroup_task_exit(t);
	/*
	* User pages must leave at process exit, not when the zombie is waited
	* for.  Besides matching normal process semantics, this is what lets an
	* OOM allocator wait for a killed address space to return physical pages.
	* TTBR0 can be dropped here: the kernel stack and text live in TTBR1.
	*
	* Mappings hold file references of their own, so dropping the address
	* space can be the last close of a device file. Like the descriptor
	* closes above it must run while this task is still schedulable: a
	* close callback that waits on another task would otherwise yield as a
	* zombie and never run again.
	*/
	sched_lock_acquire();
	mm=t->mm;
	t->mm=NULL;
	t->mm_releasing=mm!=NULL;
	sched_lock_release();
	if(mm){
		mm_deactivate();
		mm_unref(mm);
		sched_lock_acquire();
		t->mm_releasing=false;
		sched_lock_release();
	}
	{
		bool zap=false;
		sched_lock_acquire();
		if(active&&active->level>0&&task_tgid_nr(t,active)==1&&
			!task_group_alive_locked(t))zap=true;
		sched_lock_release();
		if(zap)task_zap_pid_namespace(t,active);
	}
	/*
	 * Namespaces belong to the process, not to its waitable zombie: release
	 * them here so a task reference held by an observer cannot delay mount
	 * teardown after the parent has waited for this task.
	 */
	{
		nsproxy*proxy;
		spinlock_lock(&t->context_lock);
		proxy=t->nsproxy;
		t->nsproxy=NULL;
		t->context_generation++;
		spinlock_unlock(&t->context_lock);
		nsproxy_put(proxy);
	}
	/*
	 * Settled before the zombie can be seen, or a parent in wait4 that gets
	 * no children would be given this one. Its actions are not looked at
	 * under sched_lock, so it is asked again if it or they changed meanwhile.
	 * A parent that ends leaves t to another one as it becomes a zombie, with
	 * sched_lock held for both, so t->ppid says whether it still is the parent.
	 */
	sched_lock_acquire();
	for(;;){
		parent_pid=t->signals?t->ppid:0;
		sched_lock_release();
		asked=autoreap_ask(parent_pid,&autoreap);
		sched_lock_acquire();
		if((!t->signals||t->ppid==parent_pid)&&autoreap_settled_locked(asked,parent_pid,&autoreap,&asks))break;
		sched_lock_release();
		autoreap_done(asked,&autoreap);
		sched_lock_acquire();
	}
	/* An exiting task must never leave a stale run/wait queue link behind. */
	if(t->queue_kind==TASK_QUEUE_READY){
		sched_unlink_ready_locked(t);
		t->waiting=NULL;
	}else if(t->queue_kind==TASK_QUEUE_WAIT)wait_queue_remove_task_locked(t);
	sched_timed_remove_locked(t);
	t->wake_at=0;
	t->flags|=TASK_FLAG_EXITING;
	if(sig)t->flags|=TASK_FLAG_SIGNALED;
	t->exit_code=code;
	t->exit_signal=sig;
	t->state=TASK_ZOMBIE;
	__atomic_add_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
	/*
	 * The process ends with its last thread, not its first: a leader that
	 * ended first leaves its children to the threads still running, which
	 * may wait for them, and fork more. The last thread hands them all on.
	 */
	if(!task_group_alive_locked(t)){
		task*leader=group_leader_locked(t);
		/*
		 * Orphans go to the nearest subreaper or init, which waits for them
		 * as for its own children; with neither the kernel reaps them. A
		 * kernel thread stays joinable: its owner joins it, not its creator.
		 */
		task*heir=orphan_heir_locked(leader,active);
		pid_t heir_pid=heir?heir->tgid:0,heir_thread=heir?task_adopter_locked(heir_pid):0;
		if((l=list_first(sched_tasks)))do{
			container_val(c,l,task,all);
			if(c->ppid!=t->tgid||c->tgid==t->tgid)continue;
			if(!c->signals){
				c->ppid=1;
				c->ns_ppid = 1;
				continue;
			}
			c->ppid=heir_pid;
			c->parent_thread=heir_thread;
			if(heir&&c->pid_numbers[0].ns)
				c->ns_ppid=task_tgid_nr_ns_common(
					heir,c->pid_numbers[0].ns
				);
			else c->ns_ppid=0;
			if(!heir){
				c->detached=true;
				sched_reap_note_locked(c);
				continue;
			}
			// whatever its first parent asked for, the new one is sent SIGCHLD
			if(c->pid==c->tgid)c->parent_exit_signal=SIGCHLD;
			// one that ended already has to be told of to its new parent
			if (c->pid == c->tgid && c->state == TASK_ZOMBIE) {
				tell_heir = heir_pid;
				c->handed_over = true;
			}
			// a leader that ended before its other threads still asked for all of them
			if(c->pdeath_signal&&(c->state!=TASK_ZOMBIE||
				(c->pid==c->tgid&&task_group_alive_locked(c))))
				c->pdeath_due=deaths_due=true;
		}while((l=list_next(l)));
		child_end_note_locked(&end,leader);
		if(autoreap.reaped&&leader->pid==leader->tgid&&leader->ppid==parent_pid&&
			!leader->detached&&child_end_signal_locked(leader)==SIGCHLD)task_autoreap_locked(leader);
	}else moved=task_leave_children_locked(t);
	sched_lock_release();
	if(moved)wait_queue_wake_all(&task_child_wait);
	autoreap_done(asked,&autoreap);
	pid_ns_put(active);
	pidfd_task_exit(t);
	/*
	 * Deliver orphan notifications in batches, however many children there
	 * were. Each is taken off the queue as it is picked, sent or not: sending
	 * fails only for one that is ending, and one left queued would be picked
	 * again by every later batch, which then might never come to an end.
	 */
	while(deaths_due){
		size_t n=0;
		bool more = false;
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			container_val(c,l,task,all);
			if(!c->pdeath_due)continue;
			if(n==ARRAY_SIZE(deaths)){
				more=true;
				break;
			}
			c->pdeath_due=false;
			if(!c->pdeath_signal||!task_get(c))continue;
			death_signals[n]=c->pdeath_signal;
			deaths[n++]=c;
		} while ((l = list_next(l)));
		sched_lock_release();
		for (size_t i = 0; i < n; i++) {
			// its thread is ending, but the rest of its process may not be
			if(signal_send_noinfo(deaths[i],death_signals[i])==ESRCH)
				signal_send_process(deaths[i],death_signals[i],SI_KERNEL,0);
			task_put(deaths[i]);
		}
		deaths_due = more;
	}
	if(tell_heir)task_settle_orphans(tell_heir);
	// SA_NOCLDWAIT still sends SIGCHLD, and a wait for its last child ends
	child_end_tell(&end);
	schedule();
	panic("zombie task %"FMT_64" was scheduled again",(int64_t)t->pid);
}

noreturn void task_exit(int code){
	task_exit_common(code,0);
}

/*
 * Kill every other thread of the current process: exit_group and a fatal
 * signal end the whole process, not just the thread that met them. Each is
 * killed once, so the passes end however many threads there are, and only
 * threads of this process are looked at, however many tasks run besides.
 */
static void task_kill_group(task*cur){
	task*group[GROUP_KILL_BATCH];
	size_t i,n;
	do{
		list*l;
		n=0;
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			if(t==cur||t->tgid!=cur->tgid||t->group_killed)continue;
			if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD)continue;
			if(!task_get(t))continue;
			t->group_killed=true;
			group[n++]=t;
		}while(n<GROUP_KILL_BATCH&&(l=list_next(l)));
		sched_lock_release();
		for(i=0;i<n;i++){
			(void)signal_send(group[i],SIGKILL,SI_KERNEL,0);
			task_put(group[i]);
		}
	}while(n==GROUP_KILL_BATCH);
}

// the status of the whole of cur's process, unless another thread ended it first
static void group_exit_set(task*cur,int code,int sig){
	task*leader;
	sched_lock_acquire();
	leader=group_leader_locked(cur);
	if(!leader->group_exited){
		leader->group_exited=true;
		leader->group_exit_code=code;
		leader->group_exit_signal=sig;
	}
	sched_lock_release();
}

noreturn void task_exit_group(int code){
	task*cur=task_current();
	PANIC_IF(!cur,"task_exit_group() called without a current task");
	// before the rest are killed, whose SIGKILL is not what the process ended by
	group_exit_set(cur,code,0);
	task_kill_group(cur);
	task_exit_common(code,0);
}

noreturn void task_exit_signal(int sig){
	task*cur=task_current();
	PANIC_IF(!cur,"task_exit_signal() called without a current task");
	// a thread execve ended: only it goes, the process goes on
	if(cur->exit_thread_only)task_exit_common(128+sig,sig);
	group_exit_set(cur,128+sig,sig);
	task_kill_group(cur);
	task_exit_common(128+sig,sig);
}

// whether any thread of tgid is still alive, sched_lock held
static bool exec_group_alive_locked(pid_t tgid,task*self){
	list*l;
	if((l=list_first(sched_tasks)))do{
		container_val(c,l,task,all);
		if(c==self||c->tgid!=tgid)continue;
		if(c->state!=TASK_ZOMBIE&&c->state!=TASK_DEAD)return true;
	}while((l=list_next(l)));
	return false;
}

bool task_exec_thread_candidate(task*self,task*t){
	if(!self||!t||t==self||t->tgid!=self->tgid)return false;
	if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD)return false;
	return !t->exit_thread_only;
}

#ifdef CONFIG_SCHED_SELFTEST
static exec_test_hook exec_test;
static void*exec_test_context;

// set and cleared with no exec of the test under way
void exec_test_set_hook(exec_test_hook hook,void*context){
	exec_test_context=context;
	__atomic_store_n(&exec_test,hook,__ATOMIC_RELEASE);
}

static void exec_test_notify(task*self,bool marked){
	exec_test_hook hook=__atomic_load_n(&exec_test,__ATOMIC_ACQUIRE);
	if(hook)hook(self,marked,exec_test_context);
}
#else
static void exec_test_notify(task*self,bool marked){
	(void)self;
	(void)marked;
}
#endif

/*
 * execve replaces a process, so every other thread of it ends first, as
 * Linux's de_thread() does: they share the address space the new image
 * replaces, and one left running would go on in the old one. Each is killed
 * as a thread alone, which is why it does not end the process or set its
 * status; this waits until they are off their stacks, since a thread still
 * running in the old address space must not see it change underneath it.
 *
 * EAGAIN when the process ends as a whole before they are gone: its leader
 * holds the status it ended by and stays. self has a SIGKILL to end by then.
 */
int task_exec_kill_threads(task*self){
	task*group[GROUP_KILL_BATCH];
	task*leader;
	size_t i,n;
	if(unlikely(!self))return EINVAL;
	sched_lock_acquire();
	leader=group_leader_locked(self);
	if(leader->group_exited)goto ended;
	if(leader!=self&&!__atomic_load_n(&leader->exec_successor,__ATOMIC_ACQUIRE))
		__atomic_store_n(&leader->exec_successor,task_get(self),__ATOMIC_RELEASE);
	sched_lock_release();
	exec_test_notify(self,false);
	do{
		list*l;
		n=0;
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			if(!task_exec_thread_candidate(self,t))continue;
			if(!task_get(t))continue;
			group[n++]=t;
		}while(n<GROUP_KILL_BATCH&&(l=list_next(l)));
		sched_lock_release();
		for(i=0;i<n;i++){
			sched_lock_acquire();
			if(group[i]->state!=TASK_ZOMBIE&&group[i]->state!=TASK_DEAD){
				group[i]->exit_thread_only=true;
				sched_lock_release();
				(void)signal_send(group[i],SIGKILL,SI_KERNEL,0);
			}else sched_lock_release();
			task_put(group[i]);
		}
		// one may have started another before it was marked: until none is left unmarked
	}while(n);
	exec_test_notify(self,true);
	/*
	 * The last of them drops the old address space and everything it holds
	 * before it turns zombie, so this waits for the state that says it is
	 * off its stack as well.
	 */
	for(;;){
		bool alive,offcpu;
		sched_lock_acquire();
		alive=exec_group_alive_locked(self->tgid,self);
		leader=group_leader_locked(self);
		// only a thread still alive can end the process, so none does after the last look
		if(leader->group_exited)goto ended;
		offcpu=leader==self||!leader->oncpu;
		if(!alive&&offcpu&&leader!=self){
			pid_t tid=self->pid;
			uint64_t start=leader->start_ns;
			sched_task_index_remove_locked(self);
			sched_task_index_remove_locked(leader);
			for(size_t index=0;index<PID_NS_MAX;index++){
				uint32_t swap=self->pid_numbers[index].nr;
				self->pid_numbers[index].nr=leader->pid_numbers[index].nr;
				leader->pid_numbers[index].nr=swap;
			}
			// its children stay those of this thread, by the number it takes over
			for(list*c=list_first(sched_tasks);c;c=list_next(c)){
				container_val(child,c,task,all);
				if(child->ppid==leader->pid&&child->parent_thread==tid)child->parent_thread=leader->pid;
			}
			self->parent_thread=leader->parent_thread;
			self->pid=leader->pid;
			self->tgid=self->pid;
			leader->pid=tid;
			leader->tgid=self->pid;
			self->ppid=leader->ppid;
			self->pgid=leader->pgid;
			self->sid=leader->sid;
			self->ns_ppid=leader->ns_ppid;
			self->ns_pgid=leader->ns_pgid;
			self->ns_sid=leader->ns_sid;
			self->start_ns=start;
			self->detached=false;
			// a process now, whose end its parent is told of
			self->parent_exit_signal=SIGCHLD;
			// it runs, so all there is left to report is that it continued
			self->continued_unreported=leader->continued_unreported;
			self->change_seq=leader->change_seq;
			sched_task_index_add_locked(self);
			list_obj_strip(&sched_tasks,&leader->all);
			leader->reaped=true;
			if(likely(__atomic_load_n(&sched_zombie_count,__ATOMIC_RELAXED)>0))
				__atomic_sub_fetch(&sched_zombie_count,1,__ATOMIC_RELEASE);
			task_group_reap(leader);
			sched_lock_release();
			task_free(leader);
			return 0;
		}
		// a new program has not agreed on another exit signal with its parent
		if(!alive&&offcpu)self->parent_exit_signal=SIGCHLD;
		sched_lock_release();
		if(!alive&&offcpu)return 0;
		sched_handoff_checkpoint();
		task_msleep(1);
	}
ended:
	sched_lock_release();
	(void)signal_send(self,SIGKILL,SI_KERNEL,0);
	return EAGAIN;
}

// a thread of the process led by leader that has not exited yet, sched_lock held
static bool task_group_alive_locked(task*leader){
	list*l;
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t==leader||t->tgid!=leader->tgid)continue;
		if(t->state!=TASK_ZOMBIE&&t->state!=TASK_DEAD)return true;
	}while((l=list_next(l)));
	return false;
}

wait_queue task_child_wait=wait_queue_initiator("child-wait");

/* waitid selectors and event bits, kept local to the scheduler. */
#define WAIT_P_ALL      0
#define WAIT_P_PID      1
#define WAIT_P_PGID     2
#define WAIT_P_PIDFD    3
#define WAIT_NOHANG     0x00000001
#define WAIT_STOPPED    0x00000002
#define WAIT_EXITED     0x00000004
#define WAIT_CONTINUED  0x00000008
#define WAIT_NOWAIT     0x01000000
#define WAIT_NOTHREAD   0x20000000
#define WAIT_ALL        0x40000000
#define WAIT_CLONE      0x80000000U

enum wait_event_kind{
	WAIT_EVENT_NONE,
	WAIT_EVENT_EXIT,
	WAIT_EVENT_STOP,
	WAIT_EVENT_CONT,
	WAIT_EVENT_BUSY,
};

/* Fill the exit status the same way wait4 and waitid both report it. */
static int task_wait_status_locked(task*t,int*code){
	int sig;
	if(t->group_exited){
		sig=t->group_exit_signal;
		if(sig){
			*code=2; /* CLD_KILLED */
			return sig&0x7f;
		}
		*code=1; /* CLD_EXITED */
		return (t->group_exit_code&0xff)<<8;
	}
	sig=t->exit_signal;
	if(sig){
		*code=2;
		return sig&0x7f;
	}
	*code=1;
	return (t->exit_code&0xff)<<8;
}

/*
 * A stop or continue of the process led by t that the options of a wait ask
 * for and none has reported, sched_lock held. Its first thread may have ended;
 * once all of it did, a wait that asks for ends too is told of that instead.
 * The signal is that of a thread still stopped: one killed since has not
 * stopped any more.
 */
static enum wait_event_kind task_wait_pause_locked(task*t,int options,int*sig){
	list*l;
	if(!t->stop_unreported&&!t->continued_unreported)return WAIT_EVENT_NONE;
	if((options&WAIT_EXITED)&&t->state==TASK_ZOMBIE&&!task_group_alive_locked(t))return WAIT_EVENT_NONE;
	if(t->stop_unreported&&(options&WAIT_STOPPED)&&(l=list_first(sched_tasks)))do{
		container_val(m,l,task,all);
		if(m->tgid!=t->tgid||m->state!=TASK_STOPPED)continue;
		if(!(options&WAIT_NOWAIT))t->stop_unreported=false;
		*sig=m->stop_signal;
		return WAIT_EVENT_STOP;
	}while((l=list_next(l)));
	if(!t->continued_unreported||!(options&WAIT_CONTINUED))return WAIT_EVENT_NONE;
	if(!(options&WAIT_NOWAIT))t->continued_unreported=false;
	*sig=SIGCONT;
	return WAIT_EVENT_CONT;
}

/*
 * One candidate for waitid.  The caller holds sched_lock and has already
 * decided that t is a child of cur and matches the selector.  child is set
 * when there is something to wait for: one that ended whole has nothing more
 * for a wait that does not ask for ends.
 */
static enum wait_event_kind task_wait_event_locked(
	pid_namespace*ns,task*t,int which,pid_t id,int options,
	struct k_siginfo*info,int*status,bool*child
){
	int code=0,sig=0;
	uint32_t child_pid=task_tgid_nr(t,ns);
	enum wait_event_kind kind;
	bool ended=t->state==TASK_ZOMBIE&&!task_group_alive_locked(t);
	(void)which;(void)id;
	if((kind=task_wait_pause_locked(t,options,&sig))!=WAIT_EVENT_NONE){
		if(info){
			memzero(info,sizeof(*info));
			info->si_signo=SIGCHLD;
			info->si_code=kind==WAIT_EVENT_STOP?CLD_STOPPED:CLD_CONTINUED;
			info->child.si_pid=(int32_t)child_pid;
			info->child.si_uid=t->uid;
			info->child.si_status=sig&0x7f;
		}
		*status=kind==WAIT_EVENT_STOP?((sig&0xff)<<8)|0x7f:0xffff;
		return kind;
	}
	if(ended&&!(options&WAIT_EXITED))return WAIT_EVENT_NONE;
	*child=true;
	if(!ended)return WAIT_EVENT_NONE;
	if(t->oncpu)return WAIT_EVENT_BUSY;
	*status=task_wait_status_locked(t,&code);
	if(info){
		memzero(info,sizeof(*info));
		info->si_signo=SIGCHLD;
		info->si_code=code;
		info->child.si_pid=(int32_t)child_pid;
		info->child.si_uid=t->uid;
		info->child.si_status=task_wait_info_status(*status);
	}
	return WAIT_EVENT_EXIT;
}

/*
 * Whether the options of a wait are for a child like t: with __WNOTHREAD only
 * for those of cur itself, not of its other threads. One whose end is told by
 * something else than SIGCHLD, or not at all, takes __WCLONE, which then is for
 * no other, or __WALL.
 */
static bool task_wait_eligible(const task*cur,const task*t,int options){
	if((options&WAIT_NOTHREAD)&&t->parent_thread!=cur->pid)return false;
	return (options&WAIT_ALL)||(t->parent_exit_signal!=SIGCHLD)==!!(options&WAIT_CLONE);
}

static bool task_wait_child_locked(
	task*cur,pid_namespace*ns,task*t,int which,pid_t id,int options
){
	if(!t||t==cur||t->ppid!=cur->tgid||!task_wait_eligible(cur,t,options))return false;
	if(which!=WAIT_P_PIDFD&&t->pid!=t->tgid)return false;
	if(t->state==TASK_DEAD||t->reaped)return false;
	if(!t->signals)return false;
	switch(which){
		case WAIT_P_ALL:return true;
		case WAIT_P_PID:return task_tgid_nr(t,ns)==(uint32_t)id;
		case WAIT_P_PGID:return t->ns_pgid==(id?(uint32_t)id:cur->ns_pgid);
		case WAIT_P_PIDFD:return true;
		default:return false;
	}
}

static void task_wait_reap_locked(task*t){
	task_reap_locked(t);
}

/*
 * Frees a child cur waited for, if any. Another thread of its process may be
 * asleep in a wait for that child alone, which ends now.
 */
static void task_wait_free(task*cur,task*dead){
	if(!dead)return;
	if(task_group_member_count(cur)>1)wait_queue_wake_all(&task_child_wait);
	task_free(dead);
}

intn_t task_waitid(int which,pid_t id,struct k_siginfo*info,int options){
	bool child,switching,prepared,busy;
	list*l;
	task*cur=task_current(),*dead,*pinned=NULL;
	file*pidfd_file=NULL;
	wait_queue_entry entry;
	wait_queue*queue=&task_child_wait;
	enum wait_event_kind kind;
	pid_namespace*ns;
	int status=0,r;
	if(unlikely(!cur))return -ECHILD;
	if(which==WAIT_P_PIDFD){
		pidfd_file=fd_get(id);
		if(!pidfd_file)return -EBADF;
		if(!pidfd_is_file(pidfd_file)){
			file_unref(pidfd_file);
			pidfd_file=NULL;
			return -EBADF;
		}
	}
	ns=pid_ns_active_get(cur);
	if(!ns){
		if(pidfd_file)file_unref(pidfd_file);
		return -ECHILD;
	}
	for(;;){
		child=switching=busy=false,dead=NULL,kind=WAIT_EVENT_NONE;
		// with no deadline: whatever changes what is found below wakes the queue
		r=options&WAIT_NOHANG?0:wait_queue_prepare_many(&entry,&queue,1,0,false);
		prepared=!(options&WAIT_NOHANG)&&!r;
		if(pidfd_file){
			task*next=pidfd_get_task(pidfd_file);
			if(!next){
				if(prepared)wait_queue_cancel_prepared();
				pid_ns_put(ns);
				file_unref(pidfd_file);
				return -EINVAL;
			}
			if(pinned)task_put(pinned);
			pinned=next;
		}
		sched_lock_acquire();
		if(pinned){
			if(task_wait_child_locked(cur,ns,pinned,which,id,options)){
				kind=task_wait_event_locked(
					ns,pinned,which,id,options,info,&status,&child
				);
				if(kind==WAIT_EVENT_BUSY)busy=true;
				if(kind==WAIT_EVENT_EXIT&&!(options&WAIT_NOWAIT)){
					task_wait_reap_locked(pinned);
					dead=pinned;
				}
			}
		}else if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			if(!task_wait_child_locked(cur,ns,t,which,id,options))continue;
			kind=task_wait_event_locked(
				ns,t,which,id,options,info,&status,&child
			);
			if(kind==WAIT_EVENT_NONE)continue;
			if(kind==WAIT_EVENT_BUSY){
				busy=true;
				continue;
			}
			if(kind==WAIT_EVENT_EXIT&&!(options&WAIT_NOWAIT)){
				task_wait_reap_locked(t);
				dead=t;
			}
			break;
		}while((l=list_next(l)));
		if(busy&&kind==WAIT_EVENT_NONE)kind=WAIT_EVENT_BUSY;
		sched_lock_release();
		if(prepared&&(kind!=WAIT_EVENT_NONE||!child))wait_queue_cancel_prepared();
		if(kind==WAIT_EVENT_EXIT||kind==WAIT_EVENT_STOP||kind==WAIT_EVENT_CONT){
			if(pinned)task_put(pinned);
			task_wait_free(cur,dead);
			pid_ns_put(ns);
			if(pidfd_file)file_unref(pidfd_file);
			return 0;
		}
		if(!child){
			if(pinned)task_put(pinned);
			pid_ns_put(ns);
			if(pidfd_file)file_unref(pidfd_file);
			return -ECHILD;
		}
		if(kind==WAIT_EVENT_BUSY||switching){
			cpu_relax();
			continue;
		}
		if(options&WAIT_NOHANG){
			if(pinned)task_put(pinned);
			pid_ns_put(ns);
			if(pidfd_file)file_unref(pidfd_file);
			return 0;
		}
		// it answers a handoff freeze itself
		if(prepared)r=wait_queue_sleep_prepared();
		if(r){
			if(pinned)task_put(pinned);
			pid_ns_put(ns);
			if(pidfd_file)file_unref(pidfd_file);
			return -r;
		}
	}
}

#ifdef CONFIG_SCHED_SELFTEST
static pause_test_hook pause_test;
static void*pause_test_context;

void pause_test_set_hook(pause_test_hook hook,void*context){
	if(hook)pause_test_context=context;
	__atomic_store_n(&pause_test,hook,__ATOMIC_RELEASE);
}

static void pause_test_notify(task*child,int code){
	pause_test_hook hook=__atomic_load_n(&pause_test,__ATOMIC_ACQUIRE);
	if(hook)hook(child,code,pause_test_context);
}
#else
#define pause_test_notify(child,code) do{}while(0)
#endif

/*
 * A child stopped or continued by sig, its change seq: as for one that ended,
 * but SIGCHLD only for a parent that wants to hear of that, whatever signal its
 * end is told by.
 */
void task_child_paused(task*child,int code,int sig,uint32_t seq){
	pause_test_notify(child,code);
	child_change_tell(child,0,SIGCHLD,code,sig,seq);
	wait_queue_wake_all(&task_child_wait);
}

intn_t task_wait4(pid_t pid,int*status,int options){
	bool child,switching,prepared;
	list*l;
	task*cur=task_current(),*dead;
	wait_queue_entry entry;
	wait_queue*queue=&task_child_wait;
	pid_namespace*ns;
	enum wait_event_kind kind;
	pid_t out;
	int st,r,sig;
	if(unlikely(!cur))return -ECHILD;
	ns=pid_ns_active_get(cur);
	if(!ns)return -ECHILD;
	for(;;){
		child=switching=false,dead=NULL,out=0,st=0;
		/*
		 * On the queue before looking, so a child that changes while the
		 * list is read still wakes this. There is no deadline: whatever
		 * changes what is found below wakes the queue after it did.
		 */
		r=options&1?0:wait_queue_prepare_many(&entry,&queue,1,0,false);
		prepared=!(options&1)&&!r;
		sched_lock_acquire();
		if((l=list_first(sched_tasks)))do{
			container_val(t,l,task,all);
			if(t->pid!=t->tgid)continue;
			if(t->ppid!=cur->tgid||!task_wait_eligible(cur,t,options))continue;
			// a kernel thread is joined by its owner, never waited for: an orphaned one is init's in name only
			if(!t->signals)continue;
			if(pid>0&&task_tgid_nr(t,ns)!=(uint32_t)pid)continue;
			if(pid==0&&t->ns_pgid!=cur->ns_pgid)continue;
			if(pid<-1&&t->ns_pgid!=(uint32_t)-pid)continue;
			child=true;
			// the other options have the values of those of waitid, and an end always counts
			if((kind=task_wait_pause_locked(t,options|WAIT_EXITED,&sig))!=WAIT_EVENT_NONE){
				out=(pid_t)task_tgid_nr(t,ns);
				st=kind==WAIT_EVENT_STOP?((sig&0xff)<<8)|0x7f:0xffff;
				break;
			}
			if(t->state!=TASK_ZOMBIE)continue;
			/*
			 * The process has not ended while another of its threads runs:
			 * it still holds the descriptors and memory they share.
			 */
			if(task_group_alive_locked(t))continue;
			/*
			 * Ended, and still switching off its stack, which it is not to
			 * be freed from under. It sent SIGCHLD before that, so a parent
			 * told of it that does not wait would hear nothing of it here
			 * and never again: it is waited for, as briefly as that takes.
			 */
			if(t->oncpu){
				switching=true;
				continue;
			}
			out=(pid_t)task_tgid_nr(t,ns);
			// a process ended as a whole has the status it ended by, not its leader's own
			if(t->group_exited)st=t->group_exit_signal?(t->group_exit_signal&0x7f):((t->group_exit_code&0xff)<<8);
			else st=t->exit_signal?(t->exit_signal&0x7f):((t->exit_code&0xff)<<8);
			task_reap_locked(t);
			dead=t;
			break;
		}while((l=list_next(l)));
		sched_lock_release();
		if(prepared&&(out||!child||switching))wait_queue_cancel_prepared();
		if(out){
			if(status)*status=st;
			task_wait_free(cur,dead);
			pid_ns_put(ns);
			return out;
		}
		if(!child){
			pid_ns_put(ns);
			return -ECHILD;
		}
		if(switching){
			cpu_relax();
			continue;
		}
		if(options&1){
			pid_ns_put(ns);
			return 0;
		}
		// it answers a handoff freeze itself
		if(prepared)r=wait_queue_sleep_prepared();
		if(r){
			pid_ns_put(ns);
			return -r;
		}
	}
}

static int join_task(task*t,int*code,bool handoff){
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
		if(handoff&&sched_handoff_requested_locked(cur)){
			sched_lock_release();
			sched_handoff_checkpoint();
			continue;
		}
		if(handoff)cur->handoff_waitable=true;
		wait_queue_add_locked(&t->exited,cur);
		sched_lock_release();
		schedule();
		if(handoff){
			sched_lock_acquire();
			cur->handoff_waitable=false;
			sched_lock_release();
			sched_handoff_checkpoint();
		}
	}
	// the loop above breaks while still holding sched_lock
	if(unlikely(t->state==TASK_DEAD)){
		sched_lock_release();
		RET(ESRCH);
	}
	if(code)*code=t->exit_code;
	task_reap_locked(t);
	sched_lock_release();
	task_free(t);
	return 0;
}

int task_join(task*t,int*code){
	return join_task(t,code,false);
}

int task_join_handoff(task*t,int*code){
	return join_task(t,code,true);
}

// move every task whose sleep deadline has expired back to the run queue
void sched_wake_expired(void){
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
		wait_queue_remove_task_locked(t);
		sched_enqueue_locked(t);
		woken=true;
	}
	sched_timed_publish_locked();
	sched_lock_release();
	if(woken){
		task*current=task_current();
		if(current&&!current->is_idle)current->need_resched=true;
		sched_notify();
	}
}

static wait_queue sched_reap_wait=wait_queue_initiator("task-reaper");
static bool sched_reap_pending;

static bool reap_one(void){
	list*l,*n;
	task*dead;
	dead=NULL;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		n=list_next(l);
		container_val(t,l,task,all);
		if(t->state!=TASK_ZOMBIE)continue;
		if(!t->detached)continue;
		// still switching off its stack
		if(t->oncpu)continue;
		task_reap_locked(t);
		dead=t;
		break;
	}while((l=n));
	sched_lock_release();
	if(!dead)return false;
	log_verb(
		"reaped task %"FMT_64" (%s) exit code %d",
		(int64_t)dead->pid,dead->name?:"(unnamed)",dead->exit_code
	);
	task_free(dead);
	return true;
}

static bool reap_ready(void*priv){
	(void)priv;
	return sched_reap_pending;
}

static int reaper_main(void*arg){
	(void)arg;
	for(;;){
		(void)sched_handoff_wait_until(&sched_reap_wait,reap_ready,NULL);
		sched_lock_acquire();
		sched_reap_pending=false;
		sched_lock_release();
		while(reap_one());
	}
	return 0;
}

/*
 * Wakes the reaper for a task it can free now: a detached zombie off its
 * cpu. Called under sched_lock where a task becomes one, its last switch
 * (sched_post_switch) or the detach of a task that has ended, so the reaper
 * runs once per task it frees. A zombie its parent waits for or its owner
 * joins never wakes it: woken on every schedule() while one of those stood,
 * it scanned every task under sched_lock and found nothing, without end.
 */
void sched_reap_note_locked(task*t){
	if(t->state!=TASK_ZOMBIE||!t->detached||t->oncpu||t->reaped)return;
	sched_reap_pending=true;
	wait_queue_wake_all_locked(&sched_reap_wait);
}

static void sched_reaper_start(void){
	task*t=task_create_kernel_ex(
		"task-reaper",reaper_main,NULL,TASK_PRIORITY_DEFAULT,false
	);
	int r;
	if(!t){
		log_error("cannot create task reaper: %s",strerror(errno?:ENOMEM));
		return;
	}
	if((r=task_start(t))!=0){
		task_free(t);
		log_error("cannot start task reaper: %s",strerror(r));
	}
}
REGISTER_TASK_INIT(sched_reaper_start);

/*
 * Find a task in the PID hash. The scheduler lock protects each bucket and
 * the task's PID, and a zombie stays indexed until it is reaped.
 */
task*task_find(pid_t pid){
	list*l;
	task*found=NULL;
	if(unlikely(pid<=0))return NULL;
	sched_lock_acquire();
	list_queue*bucket=&task_pid_hash[task_pid_hash_bucket(pid)];
	if((l=list_first(bucket->head)))do{
		container_val(t,l,task,pid_hash);
		if(t->pid!=pid)continue;
		found=t;
		break;
	}while((l=list_next(l)));
	sched_lock_release();
	return found;
}

task*task_find_get(pid_t pid){
	task*found;
	sched_lock_acquire();
	if((found=task_find_locked(pid)))found=task_get(found);
	sched_lock_release();
	return found;
}

size_t task_snapshot_next(task**out,size_t cap,uint64_t*last){
	list*l;
	size_t n=0;
	if(unlikely(!out||cap==0||!last))return 0;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(n>=cap)break;
		if(t->start_seq<=*last||!task_get(t))continue;
		*last=t->start_seq;
		out[n++]=t;
	}while((l=list_next(l)));
	sched_lock_release();
	return n;
}

int task_job_ids(const task*t,pid_t*pgid,pid_t*sid){
	const task*leader;
	sched_lock_acquire();
	if((leader=task_find_locked(t->tgid)))*pgid=leader->pgid,*sid=leader->sid;
	sched_lock_release();
	return leader?0:ESRCH;
}

bool task_pgrp_orphaned(pid_t pgid){
	bool orphaned=true;
	list*l;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		const task*leader,*parent;
		container_val(t,l,task,all);
		if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD||!t->signals)continue;
		// setpgid() and setsid() change the leader alone, which stays until its last thread has gone
		if(!(leader=task_find_locked(t->tgid))||leader->pgid!=pgid||leader->ppid==1)continue;
		parent=task_find_locked(leader->ppid);
		orphaned=!parent||parent->pgid==pgid||parent->sid!=leader->sid;
	}while(orphaned&&(l=list_next(l)));
	sched_lock_release();
	return orphaned;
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

int task_pid_ns_snapshot(
	pid_namespace*ns,pid_t*out,size_t cap,size_t*written,size_t*total
){
	list*l;
	size_t count=0,copied=0;
	if(unlikely(!ns||!written||!total||(!out&&cap)))RET(EINVAL);
	*written=0,*total=0;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		uint32_t nr;
		container_val(t,l,task,all);
		if(t->pid<=0||t->is_idle||t->pid!=t->tgid)continue;
		if(!(nr=task_tgid_nr(t,ns)))continue;
		if(copied<cap)out[copied++]=(pid_t)nr;
		count++;
	}while((l=list_next(l)));
	sched_lock_release();
	*written=copied,*total=count;
	return 0;
}

static void task_signal_info(const task*t,task_info_snapshot*out){
	signal_handlers*handlers;
	signal_state*signals;
	uintn_t flags;
	if(!t||!(signals=t->signals))return;
	flags=spinlock_lock_irqsave(&signals->lock);
	out->signal_pending=signals->pending;
	out->signal_blocked=signals->blocked;
	spinlock_unlock_irqrestore(&t->signals->lock,flags);
	if(t->group)out->signal_shared_pending=
		signal_group_pending_mask(t->group,~0ULL,0);
	handlers=signal_state_handlers_get(signals);
	if(!handlers)return;
	spinlock_lock(&handlers->lock);
	for(unsigned sig=1;sig<=NSIG;sig++){
		uint64_t bit=sigmask(sig);
		if(handlers->action[sig-1].handler==SIG_IGN)out->signal_ignored|=bit;
		else if(handlers->action[sig-1].handler!=SIG_DFL)
			out->signal_caught|=bit;
	}
	spinlock_unlock(&handlers->lock);
	signal_state_handlers_put(handlers);
}

static void task_info_fill_locked(task*t,task_info_snapshot*out,
	uint64_t now_ms
){
	memzero(out,sizeof(*out));
	out->pid=t->pid,out->tgid=t->tgid;
	out->ppid=t->ppid;
	out->pgid=t->pgid,out->sid=t->sid;
	out->state=t->state,out->scope=t->scope;
	out->has_mm=t->mm&&!t->mm_releasing;
	out->thread_count=0;
	out->priority=t->priority;
	out->nice_value=t->nice_value;
	out->runtime_ms=__atomic_load_n(&t->runtime_ms,__ATOMIC_RELAXED);
	uint64_t started=__atomic_load_n(&t->run_started_ms,__ATOMIC_RELAXED);
	if(t->oncpu&&started&&now_ms>=started)out->runtime_ms+=now_ms-started;
	out->utime_ms=out->runtime_ms;
	out->stime_ms=0;
	out->switches=t->switches;
	out->voluntary_switches=t->voluntary_switches;
	out->involuntary_switches=t->involuntary_switches;
	/* Linux reports the allocated descriptor table, not RLIMIT_NOFILE. */
	out->fd_limit=t->files?FD_MAX:0;
	out->sigpending_limit=t->rlimits[TASK_RLIMIT_SIGPENDING].cur;
	out->umask=0;
	out->flags=t->flags;
	out->rss_pages=t->mm?(uint64_t)mm_mapped_pages(t->mm):0;
	out->rss_limit=t->rlimits[5].cur;
	out->start_ns=t->start_ns;
	out->exit_code=t->exit_code;
	out->group_exit_code=t->group_exit_code;
	out->group_exit_signal=t->group_exit_signal;
	out->group_exited=t->group_exited;
	out->exit_signal=t->exit_signal;
	out->parent_exit_signal=t->parent_exit_signal;
	out->cpu=t->oncpu?(int)t->oncpu->index:t->last_cpu;
	out->sched_policy=t->sched_policy;
	out->uid=t->uid,out->euid=t->euid,out->suid=t->suid;
	out->fsuid=t->fsuid;
	out->gid=t->gid,out->egid=t->egid,out->sgid=t->sgid;
	out->fsgid=t->fsgid;
	out->cap_inheritable=t->cap_inheritable;
	out->cap_permitted=t->cap_permitted;
	out->cap_effective=t->cap_effective;
	out->cap_bounding = t->cap_bounding;
	out->cap_ambient=t->cap_ambient;
	out->securebits = t->securebits;
	out->no_new_privs = t->no_new_privs;
	out->seccomp_filters=seccomp_filter_count(t);
	out->ngroups=MIN(t->ngroups,TASK_NGROUPS);
	memcpy(out->groups,t->groups,out->ngroups*sizeof(out->groups[0]));
	out->aux_role = t->aux_role;
	strlcpy(out->aux_role_unit, t->aux_role_unit,
		sizeof(out->aux_role_unit));
	out->aux_role_grant_admin = t->aux_role_grant_admin;
	strlcpy(out->name,t->name?:"",sizeof(out->name));
}

static void task_info_fill_unlocked(task*t,task_info_snapshot*out){
	fs_context*fs;
	out->thread_count=task_group_member_count(t);
	task_signal_info(t,out);
	if((fs=task_fs_get(t))){
		out->umask=fs_context_get_umask(fs);
		fs_context_put(fs);
	}
}

int task_info_get_task(task*t,task_info_snapshot*out){
	uint64_t now_ms;
	if(unlikely(!t||!out))RET(EINVAL);
	if(unlikely(!task_get(t)))RET(ESRCH);
	sched_lock_acquire();
	now_ms=timer_is_initialized()?timer_read_milliseconds():0;
	task_info_fill_locked(t,out,now_ms);
	sched_lock_release();
	task_info_fill_unlocked(t,out);
	task_put(t);
	return 0;
}

int task_info_get(pid_t pid,task_info_snapshot*out){
	uint64_t now_ms;
	task*ref=NULL;
	list*l;
	if(unlikely(pid<=0||!out))RET(EINVAL);
	sched_lock_acquire();
	now_ms=timer_is_initialized()?timer_read_milliseconds():0;
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->pid!=pid||t->is_idle)continue;
		ref=task_get(t);
		if(!ref)break;
		task_info_fill_locked(ref,out,now_ms);
		sched_lock_release();
		task_info_fill_unlocked(ref,out);
		task_put(ref);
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

int task_environ_copy(task*t,mm_struct*mm,char*out,size_t cap,size_t*needed){
	size_t length;
	task_environment*env;
	if(unlikely(!t||!needed||(!out&&cap)))RET(EINVAL);
	sched_lock_acquire();
	if(t->mm!=mm){sched_lock_release();RET(EACCES);}
	env=task_environment_get(t->environ);
	sched_lock_release();
	length=env?env->length:0;
	if(out&&length&&cap>=length)memcpy(out,env->data,length);
	task_environment_put(env);
	*needed=length;
	if(!out&&cap==0)return 0;
	if(cap<length)RET(ENOSPC);
	return 0;
}

task_environment*task_environ_ref(task*t){
	task_environment*environment=NULL;
	if(!t)return NULL;
	sched_lock_acquire();
	environment=task_environment_get(t->environ);
	sched_lock_release();
	return environment;
}

static wait_queue mm_reclaim_wait=wait_queue_initiator("mm-reclaim");

static bool mm_reclaimed_locked(const task*t){
	return t->mm&&!t->mm_releasing&&(t->mm_reclaiming||t->mm->reclaiming);
}

static bool mm_reclaimed(const task*t){
	bool reclaimed;
	sched_lock_acquire();
	reclaimed=mm_reclaimed_locked(t);
	sched_lock_release();
	return reclaimed;
}

/* *error is EALREADY during another reclaim, EBUSY while a CPU or an exit uses it. */
static mm_struct*mm_reclaim_begin(task*t,int*error){
	mm_struct*mm=NULL;
	task*cur=task_current();
	mm_struct*current_mm=cur?cur->mm:NULL;
	list*l;
	*error=ESRCH;
	if(unlikely(!t))return NULL;
	sched_lock_acquire();
	/* The current task may hold mm->lock or PTE pointers during allocation. */
	if(t==cur||!t->mm||t->mm_releasing)goto out;
	if(mm_reclaimed_locked(t)){
		*error=EALREADY;
		goto out;
	}
	mm=t->mm;
	/* A sibling sharing the caller's mm can be in its allocation path too. */
	if(mm==current_mm)goto fail;
	/*
	* Preflight every sharer before changing any state. One task still live
	* on another CPU makes the whole address space unsafe to reclaim.
	*/
	if((l=list_first(sched_tasks)))do{
		container_val(peer,l,task,all);
		if(peer->mm!=mm)continue;
		if(peer->mm==current_mm)goto fail;
		if(peer->mm_reclaiming||peer->mm_releasing)goto busy;
		/* A blocked task still owns its CPU until sched_post_switch(). */
		if(peer!=cur&&peer->oncpu)goto busy;
		if(peer->state==TASK_RUNNING){
			if(peer!=cur)goto busy;
		}else if(peer->state!=TASK_READY&&peer->state!=TASK_SLEEP&&peer->state!=TASK_UNINTERRUPT)goto fail;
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
	busy:
	*error=EBUSY;
	fail:
	mm=NULL;
	out:
	sched_lock_release();
	return mm;
}

mm_struct*task_mm_reclaim_begin(task*t){
	int error;
	return mm_reclaim_begin(t,&error);
}

mm_struct*task_mm_reclaim_begin_wait(task*t,int*error){
	mm_struct*mm;
	int r;
	while(!(mm=mm_reclaim_begin(t,error))&&*error==EALREADY)
		if((r=wait_event(&mm_reclaim_wait,!mm_reclaimed(t)))){
			*error=r;
			break;
		}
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
	wait_queue_wake_all(&mm_reclaim_wait);
}

mm_struct*task_mm_get(pid_t pid){
	task*t=task_find_get(pid);
	mm_struct*mm=NULL;
	if(!t)return NULL;
	sched_lock_acquire();
	if(t->mm&&!t->mm_releasing)mm=mm_ref(t->mm);
	sched_lock_release();
	task_put(t);
	return mm;
}
int task_user_frame_copy(pid_t pid,cpu_context*out){
	task*t=task_find_get(pid);
	int r=ENODATA;
	if(!t)return ENOENT;
	r=task_user_frame_get(t,out);
	task_put(t);
	return r;
}

int task_user_frame_get(task*t,cpu_context*out){
	int r=ENODATA;
	if(unlikely(!t||!out))RET(EINVAL);
	sched_lock_acquire();
	if(t->scope==TASK_USER&&t->user_frame&&t->state!=TASK_ZOMBIE&&t->state!=TASK_DEAD){
		*out=*t->user_frame;
		r=0;
	}
	sched_lock_release();
	return r;
}

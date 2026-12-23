/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Out-of-memory victim scoring and selection
 *
 */

#define TAG "oom"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/page.h>
#include<kernel/task/signal.h>
#include<kernel/mm/lmk.h>
#include<kernel/mm/oom.h>
#include<kernel/task/cgroup.h>
#include<platform.h>

#define OOM_TASK_SNAPSHOT_MAX 128
#define OOM_RELEASE_WAIT_MS 100
#define OOM_CONTENDER_WAIT_MS 125

static spinlock oom_event_lock=spinlock_initiator;
static bool oom_event_active=false;
static task*oom_event_owner=NULL;
static task*oom_event_victim=NULL;
static uint64_t oom_events=0;
/* Only the owner of the active event touches this. */
static oom_report_limit oom_unresolved;

/* Counts the recoveries: free memory came back above the high watermark. */
static uint64_t oom_current_shortage(void){
	mm_lmk_status status;
	mm_lmk_status_get(&status);
	return status.sequence-status.episode;
}

/*
 * With nothing to kill, every allocation that fails is an event of its own,
 * thousands of them before userspace starts. The first of a shortage is told
 * in full, and then one per interval with the number left out.
 */
bool oom_report_due(oom_report_limit*limit,uint64_t shortage,uint64_t now,uint64_t*skipped){
	if(limit->shortage!=shortage)*limit=(oom_report_limit){.shortage=shortage};
	*skipped=limit->skipped;
	if(limit->reported&&now-limit->since<OOM_REPORT_INTERVAL_MS){
		limit->skipped++;
		return false;
	}
	*limit=(oom_report_limit){.shortage=shortage,.since=now,.reported=true};
	return true;
}

uint64_t oom_event_count(void){
	uint64_t n;
	spinlock_lock(&oom_event_lock);
	n=oom_events;
	spinlock_unlock(&oom_event_lock);
	return n;
}

bool oom_task_eligible(task*t,task*requester){
	int adj;
	(void)requester;
	if(unlikely(!t||t->is_idle||t->oom_victim||t->scope!=TASK_USER))return false;
	/* PID 1 is the userspace recovery anchor and must never be selected. */
	if(unlikely(t->pid<=1))return false;
	if(unlikely(!t->mm||!t->signals))return false;
	if(unlikely(t->mm->oom_victim))return false;
	if(unlikely(t->state==TASK_NEW||t->state==TASK_ZOMBIE||t->state==TASK_DEAD))return false;
	/* A declared but untouched address space releases no resident memory. */
	if(unlikely(t->mm->mapped_pages==0&&t->mm->swapped_pages==0))return false;
	if(unlikely(task_get_oom_score_adj(t,&adj)!=0))return false;
	if(unlikely(adj==OOM_SCORE_ADJ_MIN))return false;
	return true;
}

uint64_t oom_task_score(task*t,size_t total_pages){
	uint64_t resident,shared,delta,total=(uint64_t)total_pages;
	unsigned magnitude;
	int adj=0;
	if(!oom_task_eligible(t,NULL))return 0;
	if(task_get_oom_score_adj(t,&adj)!=0)return 0;
	resident=(uint64_t)t->mm->mapped_pages+(uint64_t)t->mm->swapped_pages;
	/*
	* An mm reference can keep these pages alive after one task dies.  Charge
	* only the task's releasable share so a private address space wins an
	* otherwise equal comparison.  The normal process model has one ref.
	*/
	shared=t->mm->refcnt>0?(uint64_t)t->mm->refcnt:1;
	resident=(resident+shared-1)/shared;
	/* Scale without multiplying an arbitrary page count by up to 1000. */
	magnitude=(unsigned)(adj<0?-adj:adj);
	delta=(total/1000)*magnitude+((total%1000)*magnitude)/1000;
	if(adj<0)resident=resident>delta?resident-delta:1;
	else if(adj>0){
		if(UINT64_MAX-resident<delta)resident=UINT64_MAX;
		else resident+=delta;
	}
	return resident?:1;
}

task*oom_select_from(task**tasks,size_t count,task*requester){
	task*best=NULL;
	uint64_t score,best_score=0;
	size_t i,total=mm_page_total_count();
	if(unlikely(!tasks))return NULL;
	for(i=0;i<count;i++){
		if(!oom_task_eligible(tasks[i],requester))continue;
		score=oom_task_score(tasks[i],total);
		if(!score)continue;
		if(!best||score>best_score||(score==best_score&&tasks[i]->pid<best->pid)){
			best=tasks[i];
			best_score=score;
		}
	}
	return best;
}

task*oom_select_victim(task*requester){
	task*tasks[OOM_TASK_SNAPSHOT_MAX],*best;
	size_t i,n=task_snapshot_get(tasks,ARRAYLEN(tasks));
	/* The task reference protects the object; sched_lock protects its mm. */
	sched_lock_acquire();
	best=oom_select_from(tasks,n,requester);
	sched_lock_release();
	for(i=0;i<n;i++)if(tasks[i]!=best)task_put(tasks[i]);
	return best;
}

static task*oom_select_victim_in(cgroup*root,task*requester){
	task*snapshot[OOM_TASK_SNAPSHOT_MAX],*filtered[OOM_TASK_SNAPSHOT_MAX],*best;
	size_t i,n=task_snapshot_get(snapshot,ARRAYLEN(snapshot)),count=0;
	bool requester_in=requester&&cgroup_task_in(requester,root);
	for(i=0;i<n;i++)
		if(cgroup_task_in(snapshot[i],root))filtered[count++]=snapshot[i];
	sched_lock_acquire();
	best=oom_select_from(filtered,count,requester);
	if(!best&&requester_in)
		for(i=0;i<n;i++)if(snapshot[i]==requester){
			best=requester;
			break;
		}
	sched_lock_release();
	for(i=0;i<n;i++)if(snapshot[i]!=best)task_put(snapshot[i]);
	return best;
}

static bool oom_mark_victim(
	task*t,size_t total,pid_t*pid,char*name,size_t name_len,
	size_t*mapped,uint64_t*score,int*adj,mm_struct**victim_mm,
	bool allow_empty,task*requester
){
	bool marked=false;
	if(unlikely(!t))return false;
	sched_lock_acquire();
	if((oom_task_eligible(t,NULL)||(allow_empty&&t==requester&&t->mm&&t->signals))&&
		!t->oom_victim&&!t->mm->oom_victim){
		if(victim_mm&&!(
			*victim_mm=mm_ref(t->mm)
		))goto out;
		/* Capture the score before marking the victim ineligible. */
		if(score)*score=oom_task_score(t,total);
		if(adj)task_get_oom_score_adj(t,adj);
		t->oom_victim=true;
		t->mm->oom_victim=true;
		if(pid)*pid=t->pid;
		if(name&&name_len)strlcpy(name,t->name?:"(unnamed)",name_len);
		if(mapped)*mapped=t->mm->mapped_pages;
		marked=true;
	}
	out:
	sched_lock_release();
	return marked;
}

static size_t oom_mark_shared_victims(
	mm_struct*mm,task**victims,size_t capacity
){
	task*snapshot[OOM_TASK_SNAPSHOT_MAX];
	size_t i,n,count=0;
	if(!mm||!victims||!capacity)return 0;
	n=task_snapshot_get(snapshot,MIN(capacity,ARRAYLEN(snapshot)));
	sched_lock_acquire();
	for(i=0;i<n;i++){
		task*t=snapshot[i];
		if(t->mm!=mm||!t->signals||t->scope!=TASK_USER||
			t->state==TASK_ZOMBIE||t->state==TASK_DEAD)continue;
		t->oom_victim=true;
		victims[count++]=t;
		snapshot[i]=NULL;
	}
	sched_lock_release();
	for(i=0;i<n;i++)if(snapshot[i])task_put(snapshot[i]);
	return count;
}

static void oom_unmark_shared_victims(
	mm_struct*mm,task**victims,size_t count
){
	sched_lock_acquire();
	for(size_t i=0;i<count;i++)victims[i]->oom_victim=false;
	if(mm)mm->oom_victim=false;
	sched_lock_release();
}

static bool oom_mm_release_pending(task*t){
	bool pending;
	sched_lock_acquire();
	pending=t&&(t->mm||t->mm_releasing);
	sched_lock_release();
	return pending;
}

enum oom_begin_result{
	OOM_BEGIN_OWNER,
	OOM_BEGIN_RECURSIVE,
	OOM_BEGIN_CONTENDER,
};

static enum oom_begin_result oom_begin_event(task*requester,uint64_t*event){
	enum oom_begin_result result;
	spinlock_lock(&oom_event_lock);
	if(!oom_event_active){
		oom_event_active=true;
		oom_event_owner=requester;
		*event=++oom_events;
		result=OOM_BEGIN_OWNER;
	}else if(oom_event_owner==requester||oom_event_victim==requester)
		result=OOM_BEGIN_RECURSIVE;
	else result=OOM_BEGIN_CONTENDER;
	spinlock_unlock(&oom_event_lock);
	return result;
}

static bool oom_wait_for_event(void){
	uint64_t deadline=timer_read_milliseconds()+OOM_CONTENDER_WAIT_MS;
	bool active;
	for(;;){
		spinlock_lock(&oom_event_lock);
		active=oom_event_active;
		spinlock_unlock(&oom_event_lock);
		if(!active)return true;
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
}

static void oom_end_event(void){
	spinlock_lock(&oom_event_lock);
	oom_event_owner=NULL;
	oom_event_victim=NULL;
	oom_event_active=false;
	spinlock_unlock(&oom_event_lock);
	cpu_send();
}

static bool oom_handle_allocation_common(
	cgroup*root,task*requester,unsigned order,uint32_t alloc_flags,
	size_t*victims_out,bool*requester_killed,bool*retry
){
	task*victim;
	task*victims[OOM_TASK_SNAPSHOT_MAX];
	mm_struct*victim_mm=NULL;
	uint64_t deadline,event=0,score=0,skipped=0;
	size_t before,after,total,mapped=0,victim_count=0;
	bool self=false,released=false,marked=false;
	int r=0,adj=0;
	pid_t pid=-1;
	char name[64]="(none)";
	const char*outcome="no-victim";
	enum oom_begin_result begin;
	if(victims_out)*victims_out=0;
	if(requester_killed)*requester_killed=false;
	if(retry)*retry=false;
	if(unlikely(!has_bit(alloc_flags,MM_ALLOC_OOM)))return false;
	if(unlikely(!sched_can_block()||!requester||requester->memalloc))return false;
	before=mm_page_free_count();
	begin=oom_begin_event(requester,&event);
	if(begin==OOM_BEGIN_RECURSIVE)return false;
	if(begin==OOM_BEGIN_CONTENDER){
		bool waited=oom_wait_for_event();
		if(retry)*retry=waited;
		return waited;
	}
	total=mm_page_total_count();
	if(unlikely(!(victim=root?oom_select_victim_in(root,requester):
		oom_select_victim(requester))))goto report;
	/* Selection and metadata capture are serialized with task exit. */
	if(unlikely(!oom_mark_victim(
		victim,total,&pid,name,sizeof(name),&mapped,&score,&adj,&victim_mm,
		root!=NULL,requester
	))){
		outcome="stale-victim";
		goto put;
	}
	marked=true;
	spinlock_lock(&oom_event_lock);
	oom_event_victim=victim;
	spinlock_unlock(&oom_event_lock);
	victim_count=oom_mark_shared_victims(
		victim_mm,victims,ARRAYLEN(victims)
	);
	if(!victim_count){
		outcome="stale-victim";
		goto clear_mm;
	}
	if(victims_out)*victims_out=1;
	for(size_t i=0;i<victim_count;i++){
		if(victims[i]==requester)self=true;
		if(signal_send(victims[i],SIGKILL,SI_KERNEL,0)!=0)r=ESRCH;
	}
	if(r&&!self)outcome="signal-failed";
	if(!self){
		deadline=timer_read_milliseconds()+OOM_RELEASE_WAIT_MS;
		for(;;){
			released=true;
			for(size_t i=0;i<victim_count;i++)
				if(oom_mm_release_pending(victims[i])){
					released=false;
					break;
				}
			if(released||timer_read_milliseconds()>=deadline)break;
			task_msleep(1);
		}
		if(!released&&r)outcome="signal-failed";
	}
	if(requester_killed)*requester_killed=self;
	if(self)outcome="self-kill";
	else if(released)outcome="released";
	else if(!r)outcome="release-timeout";
	clear_mm:
	oom_unmark_shared_victims(victim_mm,victims,victim_count);
	for(size_t i=0;i<victim_count;i++)task_put(victims[i]);
	if(victim_mm)mm_unref(victim_mm);
	put:
	task_put(victim);
	report:
	after=mm_page_free_count();
	/*
	* One record per event that marked a victim. Logging is intentionally
	* after allocator/mm/task locks are gone. If its own allocation fails,
	* owner detection above refuses recursion instead of starting another
	* OOM event.
	*/
	if(marked)oom_unresolved=(oom_report_limit){};
	if(marked||oom_report_due(&oom_unresolved,oom_current_shortage(),timer_read_milliseconds(),&skipped))log_warn(
		"event %"FMT_U64" order %u flags 0x%08"FMT_H32
		" free %"FMT_S"/%"FMT_S" -> %"FMT_S
		" victim %"FMT_64" (%s) rss %"FMT_S
		" score %"FMT_U64" adj %d: %s, %"FMT_U64" unresolved events not shown",
		event,order,alloc_flags,before,total,after,
		(int64_t)pid,name,mapped,score,adj,outcome,skipped
	);
	oom_end_event();
	/* Owner and contenders each get at most one post-event allocation retry. */
	return marked||after>before;
}

bool oom_handle_allocation(unsigned order,uint32_t alloc_flags){
	return oom_handle_allocation_common(
		NULL,task_current(),order,alloc_flags,NULL,NULL,NULL
	);
}

size_t oom_handle_allocation_in(
	cgroup*cg,task*requester,unsigned order,uint32_t alloc_flags,
	bool*requester_killed,bool*retry
){
	size_t victims=0;
	(void)oom_handle_allocation_common(
		cg,requester,order,alloc_flags,&victims,requester_killed,retry
	);
	return victims;
}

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
#include<list.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/spinlock.h>
#include<kernel/context.h>
#include<kernel/task.h>
#include<kernel/filesystem.h>
#include<kernel/vma.h>
#include<kernel/page.h>
#include<kernel/oom.h>

#define OOM_TASK_SNAPSHOT_MAX 128

bool oom_task_eligible(task*t,task*requester){
	(void)requester;
	if(unlikely(!t||t->is_idle||t->scope!=TASK_USER))return false;
	if(unlikely(!t->mm||!t->signals))return false;
	if(unlikely(t->state==TASK_NEW||t->state==TASK_ZOMBIE||
	   t->state==TASK_DEAD))return false;
	/* A declared but untouched address space releases no resident memory. */
	if(unlikely(t->mm->mapped_pages==0))return false;
	return true;
}

uint64_t oom_task_score(task*t,size_t total_pages){
	uint64_t resident,shared;
	(void)total_pages;
	if(!oom_task_eligible(t,NULL))return 0;
	resident=(uint64_t)t->mm->mapped_pages;
	/*
	 * An mm reference can keep these pages alive after one task dies.  Charge
	 * only the task's releasable share so a private address space wins an
	 * otherwise equal comparison.  The normal process model has one ref.
	 */
	shared=t->mm->refcnt>0?(uint64_t)t->mm->refcnt:1;
	resident=(resident+shared-1)/shared;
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
		if(!best||score>best_score||
		   (score==best_score&&tasks[i]->pid<best->pid)){
			best=tasks[i];
			best_score=score;
		}
	}
	return best;
}

task*oom_select_victim(task*requester){
	task*tasks[OOM_TASK_SNAPSHOT_MAX],*best;
	size_t i,n=task_snapshot_get(tasks,ARRAYLEN(tasks));
	best=oom_select_from(tasks,n,requester);
	for(i=0;i<n;i++)if(tasks[i]!=best)task_put(tasks[i]);
	return best;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cgroup-private.h"
#include<kernel/task/task-api.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/mm/vma.h>

#ifdef CONFIG_SCHED_SELFTEST
void(*cgroup_cpuset_test_mm)(task*,mm_struct*);
#endif

static bool below_locked(cgroup*cg,cgroup*root){
	for(;cg;cg=cg->parent)if(cg==root)return true;
	return false;
}

static bool active_locked(const cgroup*cg){
	return cg==&cgroup_root||(cg->parent&&cg->parent->cpuset_subtree);
}

static void recompute_locked(cgroup*cg){
	cpumask_t old_cpus=cg->cpuset_cpus_effective;
	nodemask_t old_mems=cg->cpuset_mems_effective;
	cpumask_t online;
	numa_cpu_mask(&cg->cpuset_cpus_effective);
	numa_memory_mask(&cg->cpuset_mems_effective);
	if(cg->parent){
		cpumask_copy(&cg->cpuset_cpus_effective,
			&cg->parent->cpuset_cpus_effective);
		nodemask_copy(&cg->cpuset_mems_effective,
			&cg->parent->cpuset_mems_effective);
	}
	if(active_locked(cg)){
		if(!cpumask_empty(&cg->cpuset_cpus))
			cpumask_and(&cg->cpuset_cpus_effective,
				&cg->cpuset_cpus_effective,&cg->cpuset_cpus);
		if(!nodemask_empty(&cg->cpuset_mems))
			nodemask_and(&cg->cpuset_mems_effective,
				&cg->cpuset_mems_effective,&cg->cpuset_mems);
	}
	numa_cpu_mask(&online);
	cpumask_and(&cg->cpuset_cpus_effective,&cg->cpuset_cpus_effective,&online);
	if(!cpumask_equal(&old_cpus,&cg->cpuset_cpus_effective)||
		!nodemask_equal(&old_mems,&cg->cpuset_mems_effective))
		cg->cpuset_generation++;
	for(list*l=cg->children.head;l;l=list_next(l))
		recompute_locked(container_of(l,cgroup,sibling));
}

static void sync_task_locked(task*t,cgroup*cg){
	if(!t||!cg)return;
	sched_task_set_cpuset(t,&cg->cpuset_cpus_effective);
	spinlock_lock(&t->mems_lock);
	nodemask_copy(&t->mems_allowed,&cg->cpuset_mems_effective);
	spinlock_unlock(&t->mems_lock);
}

static task**task_snapshot(size_t*count){
	size_t total=0,written=0,n=0;
	pid_t*pids;
	task**tasks;
	if(task_pid_snapshot(NULL,0,&written,&total)||!total)return NULL;
	if(total>SIZE_MAX/sizeof(*pids))return NULL;
	if(!(pids=malloc(total*sizeof(*pids))))return NULL;
	if(!(tasks=malloc(total*sizeof(*tasks)))){
		free(pids);
		return NULL;
	}
	if(task_pid_snapshot(pids,total,&written,&total)){
		free(pids);
		free(tasks);
		return NULL;
	}
	for(size_t i=0;i<written;i++){
		task*t=task_find_get(pids[i]);
		if(t)tasks[n++]=t;
	}
	free(pids);
	if(!n){
		free(tasks);
		return NULL;
	}
	*count=n;
	return tasks;
}

static mutex refresh_lock=mutex_initiator("cpuset-refresh");

int cgroup_cpuset_refresh(cgroup*cg){
	size_t count=0;
	task**tasks=NULL;
	mm_struct**mms=NULL;
	nodemask_t*allowed=NULL;
	bool*changed=NULL;
	int error=0;
	if(!cg)return EINVAL;
	// the masks are applied with cgroup_lock dropped: an older set must not come last
	(void)mutex_lock_uninterruptible(&refresh_lock);
	tasks=task_snapshot(&count);
	if(count&&(!(mms=calloc(count,sizeof(*mms)))||
		!(allowed=calloc(count,sizeof(*allowed)))||
		!(changed=calloc(count,sizeof(*changed))))){
		error=ENOMEM;
		goto done;
	}
	spinlock_lock(&cgroup_lock);
	recompute_locked(&cgroup_root);
	for(size_t i=0;i<count;i++){
		task*t=tasks[i];
		cgroup*at=t->cgroup?:&cgroup_root;
		if(t->cgroup_exited||!below_locked(at,cg))continue;
		if(!nodemask_equal(&t->mems_allowed,&at->cpuset_mems_effective))
			changed[i]=true;
		nodemask_copy(&allowed[i],&at->cpuset_mems_effective);
		if(changed[i])mms[i]=task_mm_ref(t);
#ifdef CONFIG_SCHED_SELFTEST
		if(changed[i]&&cgroup_cpuset_test_mm)
			cgroup_cpuset_test_mm(t,mms[i]);
#endif
		sync_task_locked(t,at);
	}
	spinlock_unlock(&cgroup_lock);
	for(size_t i=0;i<count;i++)if(changed[i]){
		(void)mempolicy_rebind_task(tasks[i],&allowed[i]);
		if(mms[i]){
			(void)mempolicy_rebind_mm(mms[i],&allowed[i]);
			(void)mempolicy_migrate_mm(mms[i],&allowed[i]);
		}
	}
	done:
	mutex_unlock(&refresh_lock);
	for(size_t i=0;i<count;i++){
		if(mms&&mms[i])mm_unref(mms[i]);
		if(tasks)task_put(tasks[i]);
	}
	free(changed);
	free(allowed);
	free(mms);
	free(tasks);
	return error;
}

int cgroup_task_mems_allowed(task*t,nodemask_t*mask){
	if(!t||!mask)return EINVAL;
	spinlock_lock(&t->mems_lock);
	nodemask_copy(mask,&t->mems_allowed);
	spinlock_unlock(&t->mems_lock);
	return 0;
}

int cgroup_task_cpus_allowed(task*t,cpumask_t*mask){
	if(!t||!mask)return EINVAL;
	spinlock_lock(&cgroup_lock);
	cpumask_copy(mask,&(t->cgroup?:&cgroup_root)->cpuset_cpus_effective);
	spinlock_unlock(&cgroup_lock);
	return 0;
}

static bool whitespace(const char*buffer,size_t size){
	for(size_t i=0;i<size;i++)
		if(buffer[i]!=' '&&buffer[i]!='\t'&&buffer[i]!='\n')return false;
	return true;
}

static int subtree_set(cgroup*cg,const char*buffer,size_t size){
	bool enable=false,disable=false,memory_enable=false,memory_disable=false;
	bool cpuset_seen=false,memory_seen=false;
	size_t at=0;
	int r=0;
	while(at<size){
		while(at<size&&(buffer[at]==' '||buffer[at]=='\t'||buffer[at]=='\n'))at++;
		if(at>=size)break;
		bool on=buffer[at]=='+';
		if(buffer[at]!='+'&&buffer[at]!='-')return EINVAL;
		at++;
		if(size-at>=6&&!memcmp(buffer+at,"cpuset",6)){
			cpuset_seen=true;
			at+=6;
			if(on)enable=true;
			else disable=true;
		}else if(size-at>=6&&!memcmp(buffer+at,"memory",6)){
			memory_seen=true;
			at+=6;
			if(on)memory_enable=true;
			else memory_disable=true;
		}else return EINVAL;
	}
	if((enable&&disable)||(memory_enable&&memory_disable))return EINVAL;
	// one write switches all it names or none
	spinlock_lock(&cgroup_lock);
	if(cg->removed)r=ENOENT;
	else if(disable)for(list*l=cg->children.head;l&&!r;l=list_next(l)){
		cgroup*child=container_of(l,cgroup,sibling);
		if(child->cpuset_subtree||!cpumask_empty(&child->cpuset_cpus)||
			!nodemask_empty(&child->cpuset_mems))r=EBUSY;
	}
	if(!r&&memory_seen)r=cgroup_memory_subtree_check_locked(cg,memory_enable);
	if(!r&&cpuset_seen)cg->cpuset_subtree=enable;
	if(!r&&memory_seen)cg->memory_subtree=memory_enable;
	spinlock_unlock(&cgroup_lock);
	return r?r:cgroup_cpuset_refresh(cg);
}

int cgroup_cpuset_set(
	cgroup*cg,enum cgroup_cpuset_file kind,const char*buffer,size_t size,
	const perm_cred*cred
){
	cpumask_t cpus;
	nodemask_t mems;
	char text[1024];
	int error=0;
	if(!cg||!buffer||size>=sizeof(text))return EINVAL;
	memcpy(text,buffer,size);
	text[size]=0;
	(void)cred;
	if(kind==CGROUP_CPUSET_SUBTREE)return subtree_set(cg,text,size);
	if(kind!=CGROUP_CPUSET_CPUS&&kind!=CGROUP_CPUSET_MEMS)return EINVAL;
	if(whitespace(text,size)){
		cpumask_zero(&cpus);
		nodemask_zero(&mems);
	}else{
		char*end=text+strlen(text);
		while(end>text&&(end[-1]==' '||end[-1]=='\t'||end[-1]=='\n'))*--end=0;
		if(kind==CGROUP_CPUSET_CPUS){
			if(!cpumask_parse_list(text,&cpus))return EINVAL;
		}else if(!nodemask_parse_list(text,&mems))return EINVAL;
	}
	spinlock_lock(&cgroup_lock);
	if(cg->removed)error=ENOENT;
	else if(!active_locked(cg))error=ENODEV;
	else if(kind==CGROUP_CPUSET_CPUS){
		cpumask_t online;
		numa_cpu_mask(&online);
		for(unsigned cpu=0;cpu<CPUMASK_MAX_CPUS;cpu++)
			if(cpumask_test(&cpus,cpu)&&!cpumask_test(&online,cpu)){
				error=EINVAL;
				break;
			}
		if(!error)cpumask_copy(&cg->cpuset_cpus,&cpus);
	}else{
		nodemask_t memory;
		numa_memory_mask(&memory);
		for(unsigned nid=0;nid<NUMA_MAX_NODES;nid++)
			if(nodemask_test(&mems,nid)&&!nodemask_test(&memory,nid)){
				error=EINVAL;
				break;
			}
		if(!error)nodemask_copy(&cg->cpuset_mems,&mems);
	}
	spinlock_unlock(&cgroup_lock);
	if(error)return error;
	return cgroup_cpuset_refresh(cg);
}

int cgroup_cpuset_text(
	cgroup*cg,enum cgroup_cpuset_file kind,char*buffer,size_t size
){
	size_t used=0;
	int written=0;
	if(!cg||!buffer||!size)return EINVAL;
	buffer[0]=0;
	spinlock_lock(&cgroup_lock);
	switch(kind){
		case CGROUP_CPUSET_CPUS:
			used=cpumask_format_list(&cg->cpuset_cpus,buffer,size);
			break;
		case CGROUP_CPUSET_CPUS_EFFECTIVE:
			used=cpumask_format_list(&cg->cpuset_cpus_effective,buffer,size);
			break;
		case CGROUP_CPUSET_MEMS:
			used=nodemask_format_list(&cg->cpuset_mems,buffer,size);
			break;
		case CGROUP_CPUSET_MEMS_EFFECTIVE:
			used=nodemask_format_list(&cg->cpuset_mems_effective,buffer,size);
			break;
		case CGROUP_CPUSET_SUBTREE:
			if(cg->cpuset_subtree)
				used+=(size_t)snprintf(buffer+used,size-used,"cpuset");
			if(cg->memory_subtree)
				used+=(size_t)snprintf(buffer+used,size-used,
					used?" memory":"memory");
			break;
		default:
			spinlock_unlock(&cgroup_lock);
			return EINVAL;
	}
	spinlock_unlock(&cgroup_lock);
	if(used>=size)return ENAMETOOLONG;
	if(size>used+1)written=snprintf(buffer+used,size-used,"\n");
	if(written<0)return EINVAL;
	return 0;
}

int cgroup_cpuset_task_started(task*t){
	if(!t)return EINVAL;
	spinlock_lock(&cgroup_lock);
	if(!t->cgroup_exited)sync_task_locked(t,t->cgroup?:&cgroup_root);
	spinlock_unlock(&cgroup_lock);
	return 0;
}

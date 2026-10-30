/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<linux/mempolicy.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/task/syscall.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/task/cgroup.h>

static bool privileged(void){
	task*t=task_current();
	return t&&t->euid==0;
}

static int target_mm(pid_t pid,mm_struct**out){
	task*t,*current=task_current();
	if(!out)RET(EINVAL);
	*out=NULL;
	if(!pid)t=task_get(current);
	else if(!(t=task_find_get(pid)))RET(ESRCH);
	if(!t)RET(ESRCH);
	if(!privileged()&&current&&t->euid!=current->euid){
		task_put(t);
		RET(EPERM);
	}
	if(!t->mm){
		task_put(t);
		RET(EINVAL);
	}
	if(t->mm->nondumpable&&!privileged()&&t!=current){
		task_put(t);
		RET(EPERM);
	}
	*out=mm_ref(t->mm);
	task_put(t);
	return *out?0:EINVAL;
}

static int translate_nodes(
	const nodemask_t*old,const nodemask_t*new,int*source,int*destination,
	size_t count
){
	unsigned ordinal=0,total=0;
	if(nodemask_weight(old)!=nodemask_weight(new)){
		for(int nid=nodemask_first(old);nid>=0;nid=nodemask_next(old,(unsigned)nid))
			if(nodemask_test(new,(unsigned)nid))continue;
			else if(total<count)source[total++]=nid;
	}else for(int nid=nodemask_first(old);nid>=0;nid=nodemask_next(old,(unsigned)nid))
		if(total<count)source[total++]=nid;
	for(size_t i=0;i<total;i++){
		destination[i]=mempolicy_node_at(new,ordinal++);
		if(destination[i]<0)return EINVAL;
	}
	return (int)total;
}

static intn_t sys_migrate_pages(
	uintn_t pid,uintn_t maxnode,uintn_t oldp,uintn_t newp,uintn_t a4,uintn_t a5
){
	nodemask_t old,new,memory;
	int source[NUMA_MAX_NODES],destination[NUMA_MAX_NODES];
	mm_struct*caller=task_current()?task_current()->mm:NULL;
	mm_struct*mm=NULL;
	uintn_t cursor=0,address;
	int failures=0,error,nid,mappings;
	(void)a4;(void)a5;
	if(!caller)return -EINVAL;
	if((error=mempolicy_get_nodes(caller,oldp,maxnode,&old)))return -error;
	if((error=mempolicy_get_nodes(caller,newp,maxnode,&new)))return -error;
	if(cgroup_task_mems_allowed(task_current(),&memory))
		numa_memory_mask(&memory);
	nodemask_and(&new,&new,&memory);
	if(nodemask_empty(&new))return -EINVAL;
	if((error=target_mm((pid_t)pid,&mm)))return -error;
	mappings=translate_nodes(
		&old,&new,source,destination,ARRAY_SIZE(source)
	);
	if(mappings<0){
		mm_unref(mm);
		return mappings;
	}
	while(!mm_next_mapped_page(mm,cursor,&address,&nid)){
		cursor=address+PAGE_SIZE;
		if(!nodemask_test(&old,(unsigned)nid))continue;
		int target=NUMA_NO_NODE;
		for(int i=0;i<mappings;i++)if(source[i]==nid){
			target=destination[i];
			break;
		}
		if(target==NUMA_NO_NODE||target==nid)continue;
		if(mm_migrate_user_page_to(mm,address,target,privileged()))failures++;
	}
	mm_unref(mm);
	return failures;
}

static intn_t sys_move_pages(
	uintn_t pid,uintn_t count,uintn_t pagesp,uintn_t nodesp,uintn_t statusp,
	uintn_t flags
){
	uintn_t*addresses=NULL;
	int*nodes=NULL,*status=NULL,error=0,failures=0;
	mm_struct*caller=task_current()?task_current()->mm:NULL;
	mm_struct*mm=NULL;
	nodemask_t memory;
	if(flags&~(MPOL_MF_MOVE|MPOL_MF_MOVE_ALL))return -EINVAL;
	if((flags&MPOL_MF_MOVE_ALL)&&!privileged())return -EPERM;
	if(!caller)return -EINVAL;
	if(count>SIZE_MAX/sizeof(uintn_t)||count>SIZE_MAX/sizeof(int))return -EINVAL;
	if(!count)return 0;
	if(!pagesp||!statusp)return -EFAULT;
	if(!(addresses=malloc((size_t)count*sizeof(*addresses)))||
		!(status=malloc((size_t)count*sizeof(*status)))){
		error=ENOMEM;
		goto done;
	}
	if(nodesp&&!(nodes=malloc((size_t)count*sizeof(*nodes)))){
		error=ENOMEM;
		goto done;
	}
	if(mm_copy_from_user(
		caller,addresses,pagesp,(size_t)count*sizeof(*addresses)
	)||(nodes&&mm_copy_from_user(
		caller,nodes,nodesp,(size_t)count*sizeof(*nodes)
	))){
		error=EFAULT;
		goto done;
	}
	if((error=target_mm((pid_t)pid,&mm)))goto done;
	if(cgroup_task_mems_allowed(task_current(),&memory))
		numa_memory_mask(&memory);
	for(size_t i=0;i<count;i++){
		addresses[i]=round_down(addresses[i],PAGE_SIZE);
		if(!nodes){
			unsigned resident;
			error=mm_page_nid(mm,addresses[i],&resident,false);
			status[i]=error?-error:(int)resident;
			if(error)error=0;
			continue;
		}
		if(nodes[i]<0||!nodemask_test(&memory,(unsigned)nodes[i])){
			status[i]=-ENODEV;
			failures++;
			continue;
		}
		unsigned resident;
		int lookup=mm_page_nid(mm,addresses[i],&resident,false);
		if(lookup){
			status[i]=-lookup;
			if(lookup!=ENOENT)failures++;
			continue;
		}
		if(resident==(unsigned)nodes[i]){
			status[i]=nodes[i];
			continue;
		}
		error=mm_migrate_user_page_to(
			mm,addresses[i],nodes[i],has_bit(flags,MPOL_MF_MOVE_ALL)
		);
		status[i]=error?-error:nodes[i];
		if(error)failures++;
	}
	if(mm_copy_to_user(caller,statusp,status,(size_t)count*sizeof(*status)))
		error=EFAULT;
	else error=0;
	done:
	if(mm)mm_unref(mm);
	free(addresses);
	free(nodes);
	free(status);
	return error?-error:failures;
}

REGISTER_SYSCALL(migrate_pages,SYS_migrate_pages,"migrate_pages",sys_migrate_pages);
REGISTER_SYSCALL(move_pages,SYS_move_pages,"move_pages",sys_move_pages);

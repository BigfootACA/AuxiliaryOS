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
#include<kernel/security/security.h>
#include<kernel/mm/numa.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/task/cgroup.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/pid.h>
#include<kernel/task/task-api.h>

#define MOVE_PAGES_CHUNK_NR 16U

static bool privileged(void){
	task*t=task_current();
	return t && task_capable(t, NS_CAP_SYS_NICE);
}

static void task_memory_mask(task*t,nodemask_t*mask){
	nodemask_t memory;
	nodemask_fill(mask);
	if(t)cgroup_task_mems_allowed(t,mask);
	numa_memory_mask(&memory);
	nodemask_and(mask,mask,&memory);
}

static int target_mm(pid_t pid,mm_struct**out,nodemask_t*memory){
	task*t,*current=task_current();
	if(!out||!memory)RET(EINVAL);
	*out=NULL;
	nodemask_zero(memory);
	if(!pid){
		t=current;
		if(!t||!t->mm)RET(EINVAL);
		int error=security_task_movememory(t);
		if(error)return error;
		task_memory_mask(t,memory);
		*out=mm_ref(t->mm);
		return *out?0:EINVAL;
	}
	if(!(t=task_find_vpid_get(pid)))RET(ESRCH);
	int error=security_task_movememory(t);
	if(error){task_put(t);return error;}
	int access=task_ptrace_mm_get(t,TASK_PTRACE_REALCREDS,out);
	if(access){
		task_put(t);
		RET(access==EACCES?EPERM:access);
	}
	task_memory_mask(t,memory);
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
	nodemask_t old,new,caller_memory,target_memory,outside;
	int source[NUMA_MAX_NODES],destination[NUMA_MAX_NODES];
	mm_struct*caller=task_current()?task_current()->mm:NULL;
	mm_struct*mm=NULL;
	uintn_t cursor=0,address;
	int failures=0,error,nid,mappings;
	(void)a4;(void)a5;
	if(!caller)return -EINVAL;
	if((error=mempolicy_get_nodes(caller,oldp,maxnode,&old)))return -error;
	if((error=mempolicy_get_nodes(caller,newp,maxnode,&new)))return -error;
	if((error=target_mm((pid_t)pid,&mm,&target_memory)))return -error;
	nodemask_andnot(&outside,&new,&target_memory);
	if(!nodemask_empty(&outside)&&!privileged()){
		mm_unref(mm);
		return -EPERM;
	}
	task_memory_mask(task_current(),&caller_memory);
	nodemask_and(&new,&new,&caller_memory);
	if(nodemask_empty(&new)){
		mm_unref(mm);
		return -EINVAL;
	}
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
	uintn_t addresses[MOVE_PAGES_CHUNK_NR];
	int nodes[MOVE_PAGES_CHUNK_NR],status[MOVE_PAGES_CHUNK_NR];
	size_t done=0;
	int error=0,failures=0;
	mm_struct*caller=task_current()?task_current()->mm:NULL;
	mm_struct*mm=NULL;
	nodemask_t memory;
	if(flags&~(MPOL_MF_MOVE|MPOL_MF_MOVE_ALL))return -EINVAL;
	if((flags&MPOL_MF_MOVE_ALL)&&!privileged())return -EPERM;
	if(!caller)return -EINVAL;
	if(count>SIZE_MAX/sizeof(uintn_t)||
		count>SIZE_MAX/sizeof(int))return -EINVAL;
	if((error=target_mm((pid_t)pid,&mm,&memory)))goto done;
	if(!count)goto done;
	if(!pagesp||!statusp){
		error=EFAULT;
		goto done;
	}
	if(pagesp<VIRT_USER_START||pagesp>VIRT_USER_END||
		count*sizeof(*addresses)>VIRT_USER_END-pagesp||
		statusp<VIRT_USER_START||statusp>VIRT_USER_END||
		count*sizeof(*status)>VIRT_USER_END-statusp||
		(nodesp&&(nodesp<VIRT_USER_START||nodesp>VIRT_USER_END||
		count*sizeof(*nodes)>VIRT_USER_END-nodesp))){
		error=EFAULT;
		goto done;
	}
	while(done<(size_t)count){
		size_t chunk=MIN((size_t)count-done,(size_t)MOVE_PAGES_CHUNK_NR);
		size_t processed=0;
		for(size_t i=0;i<chunk;i++){
			size_t index=done+i;
			if(mm_copy_from_user(caller,&addresses[i],
				pagesp+index*sizeof(*addresses),sizeof(*addresses))){
				error=EFAULT;
				break;
			}
			addresses[i]=round_down(addresses[i],PAGE_SIZE);
			if(!nodesp){
				unsigned int resident;

				error=mm_page_nid(mm,addresses[i],&resident,false);
				status[i]=error?-error:(int)resident;
				if(error)error=0;
				processed++;
				continue;
			}
			if(mm_copy_from_user(caller,&nodes[i],
				nodesp+index*sizeof(*nodes),sizeof(*nodes))){
				error=EFAULT;
				break;
			}
			if(nodes[i]<0||nodes[i]>=NUMA_MAX_NODES){
				error=ENODEV;
				break;
			}
			numa_node_t info;

			if(numa_node_get(nodes[i],&info)||!info.has_memory){
				error=ENODEV;
				break;
			}
			if(!nodemask_test(&memory,(unsigned int)nodes[i])){
				error=EACCES;
				break;
			}
			unsigned int resident;
			int lookup=mm_page_nid(mm,addresses[i],&resident,false);

			if(lookup){
				status[i]=-lookup;
				if(lookup!=ENOENT)failures++;
				processed++;
				continue;
			}
			if(resident==(unsigned int)nodes[i]){
				status[i]=nodes[i];
				processed++;
				continue;
			}
			int move_error=mm_migrate_user_page_to(
				mm,addresses[i],nodes[i],has_bit(flags,MPOL_MF_MOVE_ALL)
			);
			status[i]=move_error?-move_error:nodes[i];
			if(move_error)failures++;
			processed++;
		}
		if(processed&&mm_copy_to_user(caller,statusp+done*sizeof(*status),status,
			processed*sizeof(*status)))
			error=EFAULT;
		if(error)goto done;
		done+=chunk;
	}
	error=0;
	done:
	if(mm)mm_unref(mm);
	return error?-error:failures;
}

REGISTER_SYSCALL(migrate_pages,SYS_migrate_pages,"migrate_pages",sys_migrate_pages);
REGISTER_SYSCALL(move_pages,SYS_move_pages,"move_pages",sys_move_pages);

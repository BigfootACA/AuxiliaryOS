/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/cpumask.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/numa.h>
#include<kernel/ns/pid.h>
#include <kernel/ns/capable.h>
#include<kernel/soc/cpu.h>

static int target_task(pid_t pid, task **out, bool may_set)
{
	task*current=task_current();
	if(!out)return EINVAL;
	*out=pid?task_find_vpid_get(pid):task_get(current);
	if(!*out)return ESRCH;
	if (may_set && !task_capable(current, NS_CAP_SYS_NICE) &&
	    (!task_app_reaches_current(*out) ||
	     ((*out)->euid != current->euid && (*out)->uid != current->euid) ||
	     ((*out)->cap_permitted & ~current->cap_permitted))) {
		task_put(*out);
		*out=NULL;
		return EPERM;
	}
	return 0;
}

static size_t affinity_size(void){
	cpumask_t online;
	numa_cpu_mask(&online);
	int highest=-1;
	for(int cpu=cpumask_first(&online);cpu>=0;cpu=cpumask_next(&online,(unsigned)cpu))
		highest=cpu;
	return (size_t)((highest+64U)/64U)*sizeof(uint64_t);
}

static int get_affinity_mask(
	mm_struct*mm,uintn_t user,size_t size,cpumask_t*mask
){
	size_t bytes=MIN(size,sizeof(*mask));
	if(!bytes||mm_copy_from_user(mm,mask,user,bytes))return EFAULT;
	if(bytes<sizeof(*mask))memset((uint8_t*)mask+bytes,0,sizeof(*mask)-bytes);
	return 0;
}

static int put_affinity_mask(
	mm_struct*mm,uintn_t user,size_t size,const cpumask_t*mask
){
	size_t bytes=MIN(size,sizeof(*mask));
	if(!bytes||user<VIRT_USER_START||user>VIRT_USER_END||
		bytes>VIRT_USER_END-user)return EFAULT;
	return mm_copy_to_user(mm,user,mask,bytes)?EFAULT:0;
}

static intn_t sys_sched_setaffinity(
	uintn_t pid,uintn_t size,uintn_t user,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*target=NULL;
	cpumask_t mask;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	int error;
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -EINVAL;
	size=(unsigned int)size;
	if(size<affinity_size())return -EINVAL;
	if((error=get_affinity_mask(mm,user,size,&mask)))return -error;
	error = target_task((pid_t)pid, &target, true);
	if (error)
		return -error;
	error=sched_task_set_affinity(target,&mask);
	task_put(target);
	return error?-error:0;
}

static intn_t sys_sched_getaffinity(
	uintn_t pid,uintn_t size,uintn_t user,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*target=NULL;
	cpumask_t mask;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	int error;
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -EINVAL;
	size=(unsigned int)size;
	if(size&(sizeof(unsigned long)-1))return -EINVAL;
	if(size<affinity_size())return -EINVAL;
	size=MIN(size,sizeof(mask));
	error = target_task((pid_t)pid, &target, false);
	if (error)
		return -error;
	error=sched_task_get_affinity(target,&mask);
	task_put(target);
	if(error)return -error;
	if(put_affinity_mask(mm,user,size,&mask))return -EFAULT;
	/* Linux returns the number of bytes copied, not the user buffer size. */
	return (intn_t)size;
}

static intn_t sys_getcpu(
	uintn_t cpup,uintn_t nodep,uintn_t cachep,uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	cpu*current=cpu_get_current();
	unsigned cpu_value,nid_value;
	int nid;
	(void)cachep;(void)a3;(void)a4;(void)a5;
	if(!mm||!current)return -EFAULT;
	cpu_value=(unsigned)current->index;
	nid=__atomic_load_n(&current->numa_nid,__ATOMIC_RELAXED);
	nid_value=nid<0?0U:(unsigned)nid;
	if(cpup&&mm_copy_to_user(mm,cpup,&cpu_value,sizeof(cpu_value)))
		return -EFAULT;
	if(nodep&&mm_copy_to_user(mm,nodep,&nid_value,sizeof(nid_value)))
		return -EFAULT;
	return 0;
}

REGISTER_SYSCALL(
	affinity_set,SYS_sched_setaffinity,"sched_setaffinity",
	sys_sched_setaffinity
);
REGISTER_SYSCALL(
	affinity_get,SYS_sched_getaffinity,"sched_getaffinity",
	sys_sched_getaffinity
);
REGISTER_SYSCALL(cpu_location,SYS_getcpu,"getcpu",sys_getcpu);

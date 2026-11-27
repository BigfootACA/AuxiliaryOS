/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../vma/vma-private.h"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<context.h>
#include<platform.h>
#include<mmu.h>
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
#include <kernel/ns/capable.h>

static mempolicy_t*policy_from_user(
	unsigned mode,uintn_t mask,uintn_t maxnode,bool*is_default,int*error
){
	nodemask_t nodes;
	nodemask_t empty;
	unsigned flags=mode&MPOL_MODE_FLAGS;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	*is_default=false;
	mode&=~MPOL_MODE_FLAGS;
	if(mode>=MPOL_MAX||(flags&~MPOL_USER_NODEMASK_FLAGS)){
		*error=EINVAL;
		return NULL;
	}
	if((*error=mempolicy_get_nodes(mm,mask,maxnode,&nodes)))return NULL;
	nodemask_zero(&empty);
	if(mode==MPOL_PREFERRED&&nodemask_equal(&nodes,&empty)&&!flags)
		mode=MPOL_LOCAL;
	mempolicy_t*policy=mempolicy_create(mode,flags,&nodes);
	if(!policy){*error=errno;return NULL;}
	if(mode==MPOL_DEFAULT){
		mempolicy_put(policy);
		policy=NULL;
		*is_default=true;
	}
	return policy;
}

static int migrate_bind_range(
	mm_struct*mm,uintn_t start,uintn_t end,mempolicy_t*policy,bool move_all,
	size_t*failed
){
	uintn_t cursor=start;
	*failed=0;
	while(cursor<end){
		uintn_t address;
		int nid,target;
		if(mm_next_mapped_page(mm,cursor,&address,&nid))break;
		if(address>=end)break;
		cursor=address+PAGE_SIZE;
		target=mempolicy_target_node(
			policy,(address-start)/PAGE_SIZE,true
		);
		if(target==nid)continue;
		if(target==NUMA_NO_NODE||mm_migrate_user_page_to(
			mm,address,target,move_all
		))(*failed)++;
	}
	return 0;
}

static intn_t sys_set_mempolicy(
	uintn_t mode,uintn_t mask,uintn_t maxnode,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	int error=0;
	bool is_default;
	(void)a3;(void)a4;(void)a5;
	mempolicy_t*policy=policy_from_user(
		(unsigned)mode,mask,maxnode,&is_default,&error
	);
	if(error)return -error;
	mempolicy_task_replace(task_current(),policy);
	return 0;
}

static int mempolicy_page_node(mm_struct*mm,uintn_t address){
	bool retry=true;
	if(!mm)ERET(EINVAL);
	for(;;){
		uint8_t level=0;
		table_desc*d;
		bool leaf=false;
		unsigned nid=NUMA_NO_NODE;
		int error=ENOENT;
		spinlock_lock(&mm->lock);
		if(!mm_find_area_locked(mm,address)){
			spinlock_unlock(&mm->lock);
			ERET(EFAULT);
		}
		d=mmu_lookup_map_in(mm->root,round_down(address,PAGE_SIZE),&level);
		if(table_desc_present(d)&&level==MMU_LAST_LEVEL){
			leaf=true;
			uintn_t phys=ADDR_FROM_PAGE(d->page);
			page*p=phys_to_page(phys);
			if(p){
				nid=p->nid;
				error=0;
			}else{
				int node=numa_node_for_phys(phys);
				if(node!=NUMA_NO_NODE){
					nid=(unsigned)node;
					error=0;
				}
			}
		}
		spinlock_unlock(&mm->lock);
#ifdef CONFIG_MM_SELFTEST
		mm_mempolicy_test_after_unlock(mm,address);
#endif
		if(leaf)return error?-error:(int)nid;
		if(!retry)ERET(EFAULT);
		retry=false;
		if(mm_populate_user(mm,address))ERET(EFAULT);
	}
}

static intn_t sys_get_mempolicy(
	uintn_t modep,uintn_t maskp,uintn_t maxnode,uintn_t addr,uintn_t flags,
	uintn_t a5
){
	int result=0,value=MPOL_DEFAULT;
	nodemask_t nodes;
	mempolicy_t*policy=NULL;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	(void)a5;
	if(flags&~(MPOL_F_NODE|MPOL_F_ADDR|MPOL_F_MEMS_ALLOWED))return -EINVAL;
	if((flags&MPOL_F_MEMS_ALLOWED)&&(flags&(MPOL_F_NODE|MPOL_F_ADDR)))
		return -EINVAL;
	/*
	 * Linux checks maxnode against nr_node_ids, the highest possible node
	 * plus one, before looking at the policy. numa_max_node() is that bound.
	 */
	if(maskp&&maxnode<(uintn_t)(numa_max_node()+1))return -EINVAL;
	nodemask_zero(&nodes);
	if(flags&MPOL_F_MEMS_ALLOWED){
		nodemask_t memory;
		cgroup_task_mems_allowed(task_current(),&nodes);
		numa_memory_mask(&memory);
		nodemask_and(&nodes,&nodes,&memory);
		value=MPOL_DEFAULT;
	}else if(flags&MPOL_F_ADDR){
		if((result=mempolicy_vma_get(mm,addr,&policy)))return -result;
		if(flags&MPOL_F_NODE){
			if((result=mempolicy_page_node(mm,addr))<0){
				result=-result;
				goto done;
			}
			value=result;
			result=0;
		}else{
			value=policy?
				(int)(policy->mode|(policy->flags&MPOL_USER_NODEMASK_FLAGS)):
				MPOL_DEFAULT;
		}
	}else if(addr){
		result=EINVAL;
		goto done;
	}else if(flags&MPOL_F_NODE){
		policy=mempolicy_task_ref(task_current());
		if(!policy||policy->mode!=MPOL_INTERLEAVE){
			result=EINVAL;
			goto done;
		}
		value=mempolicy_next_node(policy);
		if(value<0){result=-value;goto done;}
	}else{
		policy=mempolicy_task_ref(task_current());
		value=policy?
			(int)(policy->mode|(policy->flags&MPOL_USER_NODEMASK_FLAGS)):
			MPOL_DEFAULT;
	}
	if(policy)nodemask_copy(&nodes,&policy->user);
	if(modep&&mm_copy_to_user(mm,modep,&value,sizeof(value)))result=EFAULT;
	if(!result&&maskp)
		result=mempolicy_put_nodes(mm,maskp,maxnode,&nodes);
done:
	mempolicy_put(policy);
	return result?-result:0;
}

static intn_t sys_mbind(
	uintn_t addr,uintn_t len,uintn_t mode,uintn_t mask,uintn_t maxnode,
	uintn_t flags
){
	int error=0;
	bool is_default;
	bool move,move_all;
	nodemask_t effective;
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	mempolicy_t*policy=policy_from_user(
		(unsigned)mode,mask,maxnode,&is_default,&error
	);
	if(error)return -error;
	if(addr%PAGE_SIZE||flags&~MPOL_MF_VALID){
		mempolicy_put(policy);
		return -EINVAL;
	}
	if ((flags & MPOL_MF_MOVE_ALL) && task_current() &&
	    !task_capable(task_current(), NS_CAP_SYS_NICE)) {
		mempolicy_put(policy);
		return -EPERM;
	}
	if(len>UINTN_MAX-addr-(PAGE_SIZE-1)){
		mempolicy_put(policy);
		return -EINVAL;
	}
	if(!len){
		mempolicy_put(policy);
		return 0;
	}
	if((mode&~MPOL_MODE_FLAGS)==MPOL_DEFAULT)flags&=~MPOL_MF_STRICT;
	move_all=has_bit(flags,MPOL_MF_MOVE_ALL);
	move=move_all||has_bit(flags,MPOL_MF_MOVE);
	error=mempolicy_bind_vma(mm,addr,(size_t)len,policy);
	if(!error&&move){
		size_t failed;
		uintn_t end=round_up(addr+(uintn_t)len,PAGE_SIZE);
		migrate_bind_range(mm,addr,end,policy,move_all,&failed);
		if(failed&&has_bit(flags,MPOL_MF_STRICT))error=EIO;
	}
	if(!error&&!move&&(flags&MPOL_MF_STRICT)){
		if(policy)nodemask_copy(&effective,&policy->effective);
		else numa_memory_mask(&effective);
		error=mempolicy_check_vma(mm,addr,(size_t)len,&effective);
	}
	mempolicy_put(policy);
	return error?-error:0;
}

REGISTER_SYSCALL(set_mempolicy,SYS_set_mempolicy,"set_mempolicy",sys_set_mempolicy);
REGISTER_SYSCALL(get_mempolicy,SYS_get_mempolicy,"get_mempolicy",sys_get_mempolicy);
REGISTER_SYSCALL(mbind,SYS_mbind,"mbind",sys_mbind);

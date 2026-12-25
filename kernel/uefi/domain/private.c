/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Runtimes of tasks that may not use the system's
 *
 * Images of one Runtime share its memory, and whatever they load stays there,
 * so only an administrator's go into the system's. Anybody else's execve gets
 * a Runtime of its own, which ends with the image. It acts with the rights the
 * image is run with, set-user-id bits and the like counted, its memory counts
 * for the creator's cgroup, and a user can have only so many of them.
 */

#include"private.h"
#include<kernel/mm/page.h>
#include<kernel/ns/capable.h>
#include<kernel/task/cgroup.h>

static spinlock private_lock=spinlock_initiator;
static list*private_domains;

bool efi_domain_capable(const efi_domain*domain,unsigned cap){
	return perm_capable(&domain->cred,cap);
}

/* What the Create and Run methods ask for as well; the capabilities of a user namespace are none here. */
bool efi_domain_shared(const perm_cred*cred){
	task*t=task_current();
	return perm_cred_capable(cred,NS_CAP_SYS_ADMIN)&&perm_capable(cred,NS_CAP_SYS_ADMIN)&&(!t||task_initial_user_ns(t));
}

bool efi_private_for(const efi_domain*domain,const perm_cred*cred){
	const perm_cred*own=&domain->cred;
	return own->uid==cred->uid&&own->gid==cred->gid&&(domain->private_foreign||own->caps==cred->caps)&&
		own->ngroups==cred->ngroups&&!memcmp(own->groups,cred->groups,own->ngroups*sizeof(own->groups[0]))&&
		!memcmp(&own->security,&cred->security,sizeof(own->security));
}

int efi_private_open(efi_domain*domain,const perm_cred*cred){
	task*t=task_current();
	domain->cred=*cred;
	/* No service's standing, and no address space that will be gone. */
	domain->cred.mm=NULL;
	domain->cred.kernel=false;
	domain->cred.role=domain->cred.service_grants=0;
	domain->cred.unit[0]=domain->cred.role_unit[0]=0;
	domain->private_foreign=t&&!task_initial_user_ns(t);
	if(domain->private_foreign)domain->cred.caps=domain->cred.permitted=0;
	unsigned total=0,mine=0;
	cgroup*group=cgroup_current();
	spinlock_lock(&private_lock);
	for(list*l=list_first(private_domains);l;l=list_next(l)){
		container_val(other,l,efi_domain,private_node);
		total++;
		if(other->cred.uid==domain->cred.uid)mine++;
	}
	bool full=total>=EFI_PRIVATE_DOMAINS||mine>=EFI_PRIVATE_DOMAINS_USER;
	if(!full){
		list_obj_add(&private_domains,&domain->private_node);
		domain->private=true;
		domain->private_group=group;
	}
	spinlock_unlock(&private_lock);
	if(full)cgroup_put(group);
	return full?EAGAIN:0;
}

void efi_private_close(efi_domain*domain){
	if(!domain->private)return;
	spinlock_lock(&private_lock);
	list_obj_strip(&private_domains,&domain->private_node);
	spinlock_unlock(&private_lock);
	cgroup_put(domain->private_group);
}

static size_t page_limit(void){
	return MIN((size_t)EFI_PRIVATE_PAGES,mm_page_total_count()/16);
}

int efi_private_charge(efi_domain*domain,mm_pinned_region*memory){
	if(!domain->private)return 0;
	size_t size=mm_pinned_size(memory),pages=size/PAGE_SIZE,limit=page_limit();
	if(pages>limit||domain->private_pages>limit-pages)return ENOMEM;
	for(size_t off=0;off<size;off+=PAGE_SIZE){
		int r=cgroup_memory_charge_page_to(phys_to_page(mm_pinned_phys_at(memory,off)),CGROUP_MEMORY_ANON,domain->private_group);
		if(!r)continue;
		while(off)cgroup_memory_uncharge_page(phys_to_page(mm_pinned_phys_at(memory,off-=PAGE_SIZE)));
		return r;
	}
	domain->private_pages+=pages;
	return 0;
}

void efi_private_uncharge(efi_domain*domain,mm_pinned_region*memory){
	if(!domain->private)return;
	size_t size=mm_pinned_size(memory);
	for(size_t off=0;off<size;off+=PAGE_SIZE)cgroup_memory_uncharge_page(phys_to_page(mm_pinned_phys_at(memory,off)));
	domain->private_pages-=size/PAGE_SIZE;
}

size_t efi_private_count(void){
	spinlock_lock(&private_lock);
	size_t count=list_count(private_domains);
	spinlock_unlock(&private_lock);
	return count;
}

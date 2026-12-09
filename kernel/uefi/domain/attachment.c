/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"attachment.h"

void efi_domain_memory_changed_locked(efi_domain*domain,efi_memory_change change){
	domain->memory_generation++;
	for(list*l=list_first(domain->attachments);l;l=list_next(l)){
		container_val(attachment,l,efi_domain_attachment,node);
		if(attachment->memory_changed)attachment->memory_changed(attachment,change);
	}
}

void efi_domain_cache_changed_locked(efi_domain*domain){
	/* Only translations change: the memory map and its key stay. */
	__atomic_add_fetch(&domain->cache_generation,1,__ATOMIC_RELEASE);
	for(list*l=list_first(domain->attachments);l;l=list_next(l)){
		container_val(attachment,l,efi_domain_attachment,node);
		if(attachment->memory_changed)attachment->memory_changed(attachment,EFI_MEMORY_MAPPING_UPDATED);
	}
}

void efi_domain_memory_reused_locked(efi_domain*domain,uintn_t physical,size_t pages){
	for(list*l=list_first(domain->attachments);l;l=list_next(l)){
		container_val(attachment,l,efi_domain_attachment,node);
		if(attachment->memory_reused)attachment->memory_reused(attachment,physical,pages);
	}
}

efi_domain_attachment*efi_domain_attachment_find(efi_domain*domain,const void*key){
	if(!domain||!key)return NULL;
	efi_domain_attachment*found=NULL;
	mutex_lock_uninterruptible(&domain->lock);
	for(list*l=list_first(domain->attachments);l;l=list_next(l)){
		container_val(attachment,l,efi_domain_attachment,node);
		if(attachment->key==key){
			found=attachment;
			break;
		}
	}
	mutex_unlock(&domain->lock);
	return found;
}

efi_status efi_domain_attachment_install(efi_domain*domain,efi_domain_attachment*attachment){
	if(!domain||!attachment||!attachment->key||!attachment->release||attachment->node.prev||attachment->node.next)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=domain->state==EFI_DOMAIN_LIVE?EFI_SUCCESS:EFI_ABORTED;
	for(list*l=list_first(domain->attachments);status==EFI_SUCCESS&&l;l=list_next(l)){
		container_val(existing,l,efi_domain_attachment,node);
		if(existing==attachment||existing->key==attachment->key)status=EFI_ALREADY_STARTED;
	}
	if(status==EFI_SUCCESS)list_obj_add(&domain->attachments,&attachment->node);
	mutex_unlock(&domain->lock);
	return status;
}

void efi_domain_attachments_clear(efi_domain*domain){
	if(!domain)return;
	for(;;){
		mutex_lock_uninterruptible(&domain->lock);
		list*node=list_first(domain->attachments);
		efi_domain_attachment*attachment=node?container_of(node,efi_domain_attachment,node):NULL;
		if(attachment)list_obj_strip(&domain->attachments,&attachment->node);
		mutex_unlock(&domain->lock);
		if(!attachment)return;
		attachment->release(attachment);
	}
}

efi_status efi_domain_attachment_pin(efi_domain*domain,efi_domain_attachment*attachment){
	if(!domain||!attachment)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->lock);
	efi_status status=EFI_NOT_FOUND;
	for(list*l=list_first(domain->attachments);l;l=list_next(l))if(l==&attachment->node){
		status=domain->state==EFI_DOMAIN_LIVE?EFI_SUCCESS:EFI_ABORTED;
		break;
	}
	if(status==EFI_SUCCESS){
		attachment->pins++;
		domain->attachment_pins++;
		efi_domain_ref(domain);
	}
	mutex_unlock(&domain->lock);
	return status;
}

void efi_domain_attachment_unpin(efi_domain*domain,efi_domain_attachment*attachment){
	if(!domain||!attachment)return;
	bool unpinned=false;
	mutex_lock_uninterruptible(&domain->lock);
	if(attachment->pins&&domain->attachment_pins){
		attachment->pins--;
		domain->attachment_pins--;
		unpinned=true;
	}
	mutex_unlock(&domain->lock);
	if(unpinned)efi_domain_unref(domain);
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../domain/domain-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/mm/page.h>

typedef struct efi_protocol_entry{
	list node;
	uintn_t handle;
	efi_guid guid;
	uintn_t interface;
	uint64_t sequence;
	bool owned_handle;
}efi_protocol_entry;

static void signal_notifications_locked(efi_domain*domain,const efi_guid*guid){
	for(list*l=list_first(domain->protocol_notifications);l;l=list_next(l)){
		container_val(notification,l,efi_protocol_notify_entry,node);
		if(!memcmp(&notification->guid,guid,sizeof(*guid)))(void)efi_event_signal(domain,notification->event);
	}
}

static bool domain_address(const efi_domain*domain,uintn_t address){
	uintn_t base=mm_pinned_phys(domain->memory);
	return address>=base&&address-base<mm_pinned_size(domain->memory);
}

efi_status efi_protocol_install(efi_domain*domain,uintn_t*handle,const efi_guid*guid,uintn_t interface,bool create){
	efi_protocol_entry*entry;
	uintn_t token;
	bool allocated=false;
	uint8_t byte;
	if(!domain||!handle||!guid)return EFI_INVALID_PARAMETER;
	if(interface&&!domain_address(domain,interface)&&mm_copy_from_user(domain->mm,&byte,interface,sizeof(byte)))return EFI_INVALID_PARAMETER;
	token=*handle;
	if(!(entry=mm_slab_alloc_flags(sizeof(*entry),0)))return EFI_OUT_OF_RESOURCES;
	memset(entry,0,sizeof(*entry));
	if(!token){
		if(!create||efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&token)!=EFI_SUCCESS){
			mm_slab_free(entry);
			return EFI_OUT_OF_RESOURCES;
		}
		allocated=true;
	}
	efi_status status=EFI_SUCCESS;
	bool found_handle=false;
	list*l;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if(domain->protocol_count==EFI_PROTOCOL_LIMIT){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	if(domain->protocol_sequence==UINT64_MAX){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	if((l=list_first(domain->protocols)))do{
		container_val(existing,l,efi_protocol_entry,node);
		if(existing->handle!=token)continue;
		found_handle=true;
		if(!memcmp(&existing->guid,guid,sizeof(*guid))){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}while((l=list_next(l)));
	if(create&&!allocated&&!found_handle){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	entry->handle=token;
	entry->guid=*guid;
	entry->interface=interface;
	entry->sequence=++domain->protocol_sequence;
	entry->owned_handle=allocated;
	list_obj_add(&domain->protocols,&entry->node);
	domain->protocol_count++;
	entry=NULL;
	*handle=token;
	signal_notifications_locked(domain,guid);
done:
	mutex_unlock(&domain->protocol_lock);
	mm_slab_free(entry);
	if(status!=EFI_SUCCESS&&allocated)efi_domain_free_owned(domain,token,1);
	return status;
}

efi_status efi_protocol_lookup(efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t*interface){
	efi_status status=EFI_INVALID_PARAMETER;
	list*l;
	if(!domain||!guid||!interface)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if((l=list_first(domain->protocols)))do{
		container_val(entry,l,efi_protocol_entry,node);
		if(entry->handle!=handle)continue;
		status=EFI_UNSUPPORTED;
		if(!memcmp(&entry->guid,guid,sizeof(*guid))){
			*interface=entry->interface;
			status=EFI_SUCCESS;
			break;
		}
	}while((l=list_next(l)));
done:
	mutex_unlock(&domain->protocol_lock);
	return status;
}

efi_status efi_protocol_modify(efi_domain*domain,uintn_t handle,const efi_guid*guid,uintn_t old,uintn_t replacement,bool remove){
	efi_status status=EFI_NOT_FOUND;
	efi_protocol_entry*detached=NULL;
	bool release=false;
	list*l;
	uint8_t byte;
	if(!domain||!guid)return EFI_INVALID_PARAMETER;
	if(!remove&&replacement&&mm_copy_from_user(domain->mm,&byte,replacement,sizeof(byte)))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if((l=list_first(domain->protocols)))do{
		container_val(entry,l,efi_protocol_entry,node);
		if(entry->handle!=handle||memcmp(&entry->guid,guid,sizeof(*guid)))continue;
		if(entry->interface!=old){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		if(remove){
			list_obj_strip(&domain->protocols,&entry->node);
			domain->protocol_count--;
			detached=entry;
			release=entry->owned_handle;
			if((l=list_first(domain->protocols)))do{
				container_val(other,l,efi_protocol_entry,node);
				if(other->handle==handle){
					if(release)other->owned_handle=true;
					release=false;
					break;
				}
			}while((l=list_next(l)));
		}else{
			if(domain->protocol_sequence==UINT64_MAX){
				status=EFI_OUT_OF_RESOURCES;
				break;
			}
			entry->interface=replacement;
			entry->sequence=++domain->protocol_sequence;
			signal_notifications_locked(domain,guid);
		}
		status=EFI_SUCCESS;
		break;
	}while((l=list_next(l)));
done:
	mutex_unlock(&domain->protocol_lock);
	mm_slab_free(detached);
	if(release)efi_domain_free_owned(domain,handle,1);
	return status;
}

void efi_protocol_remove_handle(efi_domain*domain,uintn_t handle){
	list*l,*next;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if((l=list_first(domain->protocols)))do{
		next=list_next(l);
		container_val(entry,l,efi_protocol_entry,node);
		if(handle&&entry->handle!=handle)continue;
		list_obj_strip(&domain->protocols,&entry->node);
		domain->protocol_count--;
		mm_slab_free(entry);
	}while((l=next));
	mutex_unlock(&domain->protocol_lock);
}

efi_status efi_protocol_first(efi_domain*domain,const efi_guid*guid,uintn_t*interface){
	efi_status status=EFI_NOT_FOUND;
	list*l;
	if(!domain||!guid||!interface)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if((l=list_first(domain->protocols)))do{
		container_val(entry,l,efi_protocol_entry,node);
		if(memcmp(&entry->guid,guid,sizeof(*guid)))continue;
		*interface=entry->interface;
		status=EFI_SUCCESS;
		break;
	}while((l=list_next(l)));
done:
	mutex_unlock(&domain->protocol_lock);
	return status;
}

size_t efi_protocol_handles(efi_domain*domain,const efi_guid*guid,uintn_t*handles,size_t capacity){
	size_t count=0;
	list*l;
	if(!domain||!handles||!capacity)return 0;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if((l=list_first(domain->protocols)))do{
		container_val(entry,l,efi_protocol_entry,node);
		if(guid&&memcmp(&entry->guid,guid,sizeof(*guid)))continue;
		bool duplicate=false;
		for(size_t i=0;i<count;i++)if(handles[i]==entry->handle)duplicate=true;
		if(!duplicate&&count<capacity)handles[count++]=entry->handle;
	}while((l=list_next(l)));
	mutex_unlock(&domain->protocol_lock);
	return count;
}

efi_status efi_protocol_register_notify(efi_domain*domain,const efi_guid*guid,uintn_t event,uintn_t*registration){
	efi_protocol_notify_entry*entry;
	uintn_t backing=0;
	efi_status status;
	if(!domain||!guid||!registration)return EFI_INVALID_PARAMETER;
	if((status=efi_event_validate(domain,event))!=EFI_SUCCESS)return status;
	if((status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&backing))!=EFI_SUCCESS)return status;
	if(!(entry=mm_slab_alloc_flags(sizeof(*entry),0))){
		efi_domain_free_owned(domain,backing,1);
		return EFI_OUT_OF_RESOURCES;
	}
	memset(entry,0,sizeof(*entry));
	entry->guid=*guid,entry->event=event,entry->registration=backing,entry->backing=backing;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE)status=EFI_ABORTED;
	else if(domain->protocol_notification_count>=EFI_PROTOCOL_LIMIT)status=EFI_OUT_OF_RESOURCES;
	else status=efi_event_validate(domain,event);
	if(status!=EFI_SUCCESS)goto fail;
	list_obj_add(&domain->protocol_notifications,&entry->node);
	domain->protocol_notification_count++;
	*registration=backing;
	mutex_unlock(&domain->protocol_lock);
	return EFI_SUCCESS;
fail:
	mutex_unlock(&domain->protocol_lock);
	mm_slab_free(entry);
	efi_domain_free_owned(domain,backing,1);
	return status;
}

static efi_protocol_notify_entry*find_notification_locked(efi_domain*domain,uintn_t registration){
	for(list*l=list_first(domain->protocol_notifications);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_notify_entry,node);
		if(entry->registration==registration)return entry;
	}
	return NULL;
}

efi_status efi_protocol_notify_read(
	efi_domain*domain,uintn_t registration,const efi_guid*guid,efi_protocol_notify_emit emit,void*context
){
	efi_status status=EFI_INVALID_PARAMETER;
	efi_protocol_entry*selected=NULL;
	if(!domain||!emit)return status;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	efi_protocol_notify_entry*notification=find_notification_locked(domain,registration);
	if(!notification||(guid&&memcmp(guid,&notification->guid,sizeof(*guid))))goto done;
	for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(memcmp(&entry->guid,&notification->guid,sizeof(entry->guid))||entry->sequence<=notification->cursor)continue;
		if(!selected||entry->sequence<selected->sequence)selected=entry;
	}
	status=EFI_NOT_FOUND;
	if(selected){
		status=emit(selected->handle,selected->interface,context);
		if(status==EFI_SUCCESS)notification->cursor=selected->sequence;
	}
done:
	mutex_unlock(&domain->protocol_lock);
	return status;
}

efi_status efi_protocol_unregister_notify(efi_domain*domain,uintn_t registration){
	efi_protocol_notify_entry*entry;
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	entry=find_notification_locked(domain,registration);
	if(!entry){
		mutex_unlock(&domain->protocol_lock);
		return EFI_INVALID_PARAMETER;
	}
	list_obj_strip(&domain->protocol_notifications,&entry->node);
	domain->protocol_notification_count--;
	mutex_unlock(&domain->protocol_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE)efi_domain_free_owned(domain,entry->backing,1);
	mm_slab_free(entry);
	return EFI_SUCCESS;
}

void efi_protocol_remove_event(efi_domain*domain,uintn_t event){
	for(;;){
		efi_protocol_notify_entry*entry=NULL;
		mutex_lock_uninterruptible(&domain->protocol_lock);
		for(list*l=list_first(domain->protocol_notifications);l;l=list_next(l)){
			container_val(found,l,efi_protocol_notify_entry,node);
			if(!event||found->event==event){
				entry=found;
				break;
			}
		}
		if(!entry){
			mutex_unlock(&domain->protocol_lock);
			return;
		}
		list_obj_strip(&domain->protocol_notifications,&entry->node);
		domain->protocol_notification_count--;
		mutex_unlock(&domain->protocol_lock);
		if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE&&entry->backing)
			efi_domain_free_owned(domain,entry->backing,1);
		mm_slab_free(entry);
	}
}

void efi_protocol_notifications_clear(efi_domain*domain){
	efi_protocol_remove_event(domain,0);
}

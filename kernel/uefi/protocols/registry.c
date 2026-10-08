/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../domain/domain-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/mm/page.h>

typedef struct efi_protocol_entry{
	list node;
	uintn_t handle;
	efi_guid guid;
	uintn_t interface;
	bool owned_handle;
}efi_protocol_entry;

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
	entry->owned_handle=allocated;
	list_obj_add(&domain->protocols,&entry->node);
	domain->protocol_count++;
	entry=NULL;
	*handle=token;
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
		}else entry->interface=replacement;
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

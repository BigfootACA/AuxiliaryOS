/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<efi/guids/debug_image_info.h>
#include"../providers/provider-private.h"

efi_image_record*efi_image_ref(efi_image_record*record){
	if(record)__atomic_add_fetch(&record->refs,1,__ATOMIC_RELAXED);
	return record;
}

void efi_image_unref(efi_image_record*record){
	if(!record||__atomic_sub_fetch(&record->refs,1,__ATOMIC_ACQ_REL))return;
	efi_domain*domain=record->domain;
	if(record->metadata)efi_domain_free_owned(domain,record->metadata,1);
	if(record->details)efi_domain_free_owned(domain,record->details,record->detail_pages);
	if(record->stack)efi_domain_free_owned(domain,record->stack,EFI_IMAGE_STACK_PAGES);
	if(record->allocation)efi_domain_free_owned(domain,record->allocation,record->pages);
	free(record);
}

efi_image_record*efi_image_find_get(efi_domain*domain,uintn_t handle){
	efi_image_record*result=NULL;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state==EFI_DOMAIN_LIVE)for(list*l=list_first(domain->loaded_images);l;l=list_next(l)){
		container_val(record,l,efi_image_record,node);
		if(record->metadata==handle){
			result=efi_image_ref(record);
			break;
		}
	}
	mutex_unlock(&domain->lock);
	return result;
}

efi_image_record*efi_image_code_owner_get(efi_domain*domain,uintn_t address){
	efi_image_record*result=NULL;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state==EFI_DOMAIN_LIVE)for(list*l=list_first(domain->loaded_images);l;l=list_next(l)){
		container_val(record,l,efi_image_record,node);
		uintn_t end=record->allocation+record->pages*PAGE_SIZE;
		if(address<record->base||address>=end)continue;
		result=efi_image_ref(record);
		break;
	}
	mutex_unlock(&domain->lock);
	return result;
}

efi_image_record*efi_image_callback_pin_locked(efi_image_record*record){
	if(!record)return NULL;
	efi_domain*domain=record->domain;
	bool callable=domain->state==EFI_DOMAIN_LIVE&&(record->state==EFI_IMAGE_RUNNING||record->state==EFI_IMAGE_RESIDENT);
	if(callable){
		record->calls++;
		efi_image_ref(record);
	}
	if(callable)return record;
	return NULL;
}

efi_image_record*efi_image_callback_pin(efi_image_record*record){
	if(!record)return NULL;
	mutex_lock_uninterruptible(&record->domain->lock);
	efi_image_record*pin=efi_image_callback_pin_locked(record);
	mutex_unlock(&record->domain->lock);
	return pin;
}

bool efi_image_notifications_ready(const efi_image_record*record){
	efi_image_state state=__atomic_load_n(&record->state,__ATOMIC_ACQUIRE);
	return state==EFI_IMAGE_RUNNING||state==EFI_IMAGE_RESIDENT;
}

efi_image_record*efi_image_callback_get(efi_domain*domain,uintn_t handle){
	efi_image_record*record=efi_image_find_get(domain,handle);
	efi_image_record*pin=efi_image_callback_pin(record);
	efi_image_unref(record);
	return pin;
}

void efi_image_call_put(efi_image_record*record){
	if(!record)return;
	mutex_lock_uninterruptible(&record->domain->lock);
	if(record->calls)record->calls--;
	mutex_unlock(&record->domain->lock);
	efi_image_unref(record);
}

void efi_image_detach(efi_image_record*record){
	if(!record)return;
	efi_domain*domain=record->domain;
	bool removed=false;
	mutex_lock_uninterruptible(&domain->lock);
	if(record->registered){
		list_obj_strip(&domain->loaded_images,&record->node);
		record->registered=false;
		domain->image_count--;
		removed=true;
	}
	efi_image_state_set(record,EFI_IMAGE_DEAD);
	mutex_unlock(&domain->lock);
	if(!removed)return;
	if(domain->debug_image_table){
		mutex_lock_uninterruptible(&domain->lock);
		efi_debug_image_info_table_header*table=(void*)mm_phys_to_virt(domain->debug_image_table);
		table->update_status|=EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS;
		efi_debug_image_info*entries=table->efi_debug_image_info_table
			?(void*)mm_phys_to_virt(table->efi_debug_image_info_table):NULL;
		bool found=false;
		for(size_t i=0;entries&&i<table->table_size;i++){
			efi_debug_image_info_normal*normal=(void*)mm_phys_to_virt(entries[i].normal_image);
			if(normal->image_handle!=record->metadata)continue;
			for(size_t j=i+1;j<table->table_size;j++)entries[j-1]=entries[j];
			table->table_size--;
			found=true;
			break;
		}
		if(found)table->update_status|=EFI_DEBUG_IMAGE_INFO_TABLE_MODIFIED;
		table->update_status&=~EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS;
		mutex_unlock(&domain->lock);
	}
	efi_providers_image_remove(domain,record);
	efi_events_remove_image(domain,record->metadata);
	efi_protocol_remove_handle(domain,record->metadata);
	efi_image_unref(record);
}

void efi_image_debug_publish(efi_domain*domain,efi_image_record*record){
	if(!domain||!record||!domain->debug_image_table)return;
	mutex_lock_uninterruptible(&domain->lock);
	efi_debug_image_info_table_header*table=(void*)mm_phys_to_virt(domain->debug_image_table);
	table->update_status|=EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS;
	if(table->table_size<domain->debug_image_capacity){
		if(!domain->debug_image_entries&&
			efi_allocate_locked(
				domain,allocate_any_pages,efi_bs_data,1,EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,
				&domain->debug_image_entries
			)!=EFI_SUCCESS)goto done;
		if(!domain->debug_image_records&&
			efi_allocate_locked(
				domain,allocate_any_pages,efi_bs_data,1,EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,
				&domain->debug_image_records
			)!=EFI_SUCCESS)goto done;
		if(!table->efi_debug_image_info_table)table->efi_debug_image_info_table=domain->debug_image_entries;
		uintn_t normal_address=domain->debug_image_records+table->table_size*sizeof(efi_debug_image_info_normal);
		efi_debug_image_info_normal*normal=(void*)mm_phys_to_virt(normal_address);
		*normal=(efi_debug_image_info_normal){.image_info_type=EFI_DEBUG_IMAGE_INFO_TYPE_NORMAL,
			.loaded_image_protocol_instance=record->metadata,.image_handle=record->metadata};
		efi_debug_image_info*entries=(void*)mm_phys_to_virt(domain->debug_image_entries);
		entries[table->table_size].normal_image=normal_address;
		table->table_size++;
		table->update_status|=EFI_DEBUG_IMAGE_INFO_TABLE_MODIFIED;
	}
done:
	table->update_status&=~EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS;
	mutex_unlock(&domain->lock);
}

void efi_images_clear(efi_domain*domain){
	for(;;){
		efi_image_record*record=NULL;
		mutex_lock_uninterruptible(&domain->lock);
		list*l=list_first(domain->loaded_images);
		if(l){
			record=container_of(l,efi_image_record,node);
			efi_image_ref(record);
		}
		mutex_unlock(&domain->lock);
		if(!record)break;
		efi_image_detach(record);
		efi_image_unref(record);
	}
}

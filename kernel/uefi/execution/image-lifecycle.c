/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include<efi/guids/debug_image_info.h>
#include<efi/efi_string.h>
#include"../providers/provider-private.h"

efi_image_record*efi_image_ref(efi_image_record*record){
	if(record)__atomic_add_fetch(&record->refs,1,__ATOMIC_RELAXED);
	return record;
}

void efi_image_unref(efi_image_record*record){
	if(!record||__atomic_sub_fetch(&record->refs,1,__ATOMIC_ACQ_REL))return;
	efi_domain*domain=record->domain;
	efi_status metadata_free=record->metadata?
		efi_protocol_free_owned_guarded(domain,record->metadata,1):EFI_SUCCESS;
	if(record->details){
		if(record->metadata&&metadata_free!=EFI_SUCCESS)(void)efi_protocol_defer_owned_free(
			domain,record->details,record->detail_pages,record->metadata,1
		);
		else (void)efi_protocol_free_owned_guarded(
			domain,record->details,record->detail_pages
		);
	}
	if(record->stack)efi_domain_free_owned(domain,record->stack,EFI_IMAGE_STACK_PAGES);
	if(record->allocation){
		if(record->metadata&&metadata_free!=EFI_SUCCESS)(void)efi_protocol_defer_owned_free(
			domain,record->allocation,record->pages,record->metadata,1
		);
		else (void)efi_protocol_free_owned_guarded(
			domain,record->allocation,record->pages
		);
	}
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

static void debug_images_update_locked(efi_domain*domain){
	if(!domain->debug_image_table)return;
	efi_debug_image_info_table_header*table=(void*)mm_phys_to_virt(domain->debug_image_table);
	__atomic_fetch_or(&table->update_status,EFI_DEBUG_IMAGE_INFO_UPDATE_IN_PROGRESS,__ATOMIC_SEQ_CST);
	efi_debug_image_info*entries=(void*)mm_phys_to_virt(domain->debug_image_entries);
	efi_debug_image_info_normal*records=(void*)mm_phys_to_virt(domain->debug_image_records);
	size_t count=0;
	for(list*node=list_first(domain->loaded_images);node&&count<domain->debug_image_capacity;node=list_next(node)){
		container_val(image,node,efi_image_record,node);
		records[count]=(efi_debug_image_info_normal){.image_info_type=EFI_DEBUG_IMAGE_INFO_TYPE_NORMAL,
			.loaded_image_protocol_instance=image->loaded_interface,.image_handle=image->metadata};
		entries[count].normal_image=domain->debug_image_records+count*sizeof(*records);
		count++;
	}
	memzero(records+count,(domain->debug_image_capacity-count)*sizeof(*records));
	memzero(entries+count,(domain->debug_image_capacity-count)*sizeof(*entries));
	table->table_size=count;
	table->efi_debug_image_info_table=domain->debug_image_entries;
	__atomic_store_n(&table->update_status,EFI_DEBUG_IMAGE_INFO_TABLE_MODIFIED,__ATOMIC_RELEASE);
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
		debug_images_update_locked(domain);
	}
	efi_image_state_set(record,EFI_IMAGE_DEAD);
	mutex_unlock(&domain->lock);
	if(!removed)return;
	efi_providers_image_remove(domain,record);
	efi_events_remove_image(domain,record->metadata);
	efi_status protocol_status=efi_protocol_remove_handle(domain,record->metadata);
	if(protocol_status!=EFI_SUCCESS)log_warn(
		"efi-image: retaining metadata handle after teardown: %s",
		efi_status_to_string(protocol_status)
	);
	efi_image_unref(record);
}

void efi_image_debug_publish(efi_domain*domain,efi_image_record*record){
	if(!domain||!record||!domain->debug_image_table)return;
	mutex_lock_uninterruptible(&domain->lock);
	debug_images_update_locked(domain);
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

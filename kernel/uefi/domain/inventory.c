/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"

static spinlock inventory_lock=spinlock_initiator;
static list*inventory_domains;

void efi_inventory_lock(void){
	mm_inventory_write_begin();
	spinlock_lock(&inventory_lock);
}

void efi_inventory_unlock(void){
	spinlock_unlock(&inventory_lock);
	mm_inventory_write_end();
}

void efi_inventory_add(efi_domain*domain){
	efi_inventory_lock();
	list_obj_add(&inventory_domains,&domain->inventory);
	domain->inventoried=true;
	efi_inventory_unlock();
}

void efi_inventory_remove(efi_domain*domain){
	if(!domain->inventoried)return;
	efi_inventory_lock();
	list_obj_strip(&inventory_domains,&domain->inventory);
	domain->inventoried=false;
	efi_inventory_unlock();
}

bool efi_inventory_description(efi_domain*viewer,uintn_t physical,efi_memory_descriptor*descriptor){
	list*l;
	bool found=false;
	spinlock_lock(&inventory_lock);
	if((l=list_first(inventory_domains)))do{
		container_val(domain,l,efi_domain,inventory);
		uintn_t base=mm_pinned_phys(domain->memory);
		if(physical<base||physical-base>=domain->pages*PAGE_SIZE)continue;
		const efi_page_record*record=&domain->records[(physical-base)/PAGE_SIZE];
		descriptor->attribute=EFI_MEMORY_WB;
		if(record->source==EFI_ALLOCATION_FREE){
			descriptor->type=viewer==domain?efi_conventional_memory:efi_reserved_memory_type;
		}else{
			descriptor->type=record->type;
			if(!(record->prot&VM_EXEC))descriptor->attribute|=EFI_MEMORY_XP;
			if(!(record->prot&VM_WRITE))descriptor->attribute|=EFI_MEMORY_RO;
			if(!(record->prot&VM_READ))descriptor->attribute|=EFI_MEMORY_RP;
			if(record->type==efi_rs_code||record->type==efi_rs_data)descriptor->attribute|=EFI_MEMORY_RUNTIME;
		}
		found=true;
		break;
	}while((l=list_next(l)));
	spinlock_unlock(&inventory_lock);
	return found;
}

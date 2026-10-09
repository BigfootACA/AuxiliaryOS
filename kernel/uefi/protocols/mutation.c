/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol-private.h"

efi_status efi_protocol_mutation_drivers(
	efi_domain*domain,uintn_t handle,const efi_protocol_binding*pairs,size_t count,
	uintn_t*drivers,size_t capacity,size_t*driver_count
){
	if(!domain||!driver_count||count>EFI_PROTOCOL_LIMIT||(count&&!pairs)||(capacity&&!drivers))return EFI_INVALID_PARAMETER;
	for(size_t i=0;i<count;i++)for(size_t j=0;j<i;j++)if(!memcmp(&pairs[i].guid,&pairs[j].guid,sizeof(efi_guid)))return EFI_INVALID_PARAMETER;
	uintn_t*seen=NULL;
	size_t limit=0;
	size_t used=0;
	*driver_count=0;
	efi_status status=EFI_SUCCESS;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain)){
		status=EFI_ABORTED;
		goto done;
	}
	if(!efi_protocol_has_handle_locked(domain,handle)){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	for(size_t i=0;i<count;i++){
		efi_protocol_entry*entry=efi_protocol_find_locked(domain,handle,&pairs[i].guid);
		if(!entry||entry->interface!=pairs[i].interface){
			status=EFI_NOT_FOUND;
			goto done;
		}
		for(list*l=list_first(entry->opens);l;l=list_next(l)){
			container_val(open,l,efi_protocol_open_entry,node);
			if(open->info.attrs&EFI_OPEN_PROTOCOL_BY_DRIVER)limit++;
		}
	}
	if(limit&&!(seen=mm_slab_alloc_flags(limit*sizeof(*seen),0))){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	for(size_t i=0;i<count;i++){
		efi_protocol_entry*entry=efi_protocol_find_locked(domain,handle,&pairs[i].guid);
		for(list*l=list_first(entry->opens);l;l=list_next(l)){
			container_val(open,l,efi_protocol_open_entry,node);
			if(!(open->info.attrs&EFI_OPEN_PROTOCOL_BY_DRIVER))continue;
			uintn_t agent=(uintn_t)open->info.agent;
			bool duplicate=false;
			for(size_t j=0;j<used;j++)if(seen[j]==agent)duplicate=true;
			if(!duplicate){
				if(used==limit){
					status=EFI_OUT_OF_RESOURCES;
					goto done;
				}
				seen[used++]=agent;
			}
		}
	}
	*driver_count=used;
	if(used>capacity)status=EFI_BUFFER_TOO_SMALL;
	else if(used)memcpy(drivers,seen,used*sizeof(*drivers));
done:
	mutex_unlock(&domain->protocol_lock);
	mm_slab_free(seen);
	return status;
}

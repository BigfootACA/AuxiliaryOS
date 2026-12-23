/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-protocol"
#include"protocol-private.h"
#include<kernel/core/log.h>

void efi_protocol_observers_notify(efi_domain*domain,const efi_guid*guid){
	FOREACH_INITDATA(INITDATA_EFI_PROTOCOL_OBSERVER,item){
		efi_protocol_observer observer=(efi_protocol_observer)item.data->value;
		if(observer)observer(domain,guid);
	}
}

efi_status efi_protocol_view_get(efi_domain*domain,uintn_t handle,const efi_guid*guid,efi_protocol_view*view){
	if(!domain||!guid||!view)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	efi_status status=EFI_ABORTED;
	if(efi_protocol_live(domain)){
		efi_protocol_entry*entry=efi_protocol_find_locked(domain,handle,guid);
		status=entry?EFI_SUCCESS:EFI_NOT_FOUND;
		if(entry)*view=(efi_protocol_view){entry->handle,entry->interface,entry->sequence};
	}
	mutex_unlock(&domain->protocol_lock);
	return status;
}

efi_status efi_protocol_views(efi_domain*domain,const efi_guid*guid,efi_protocol_view*views,size_t capacity,size_t*count){
	if(!domain||!guid||!count||(!views&&capacity))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	efi_status status=EFI_SUCCESS;
	size_t total=0;
	if(!efi_protocol_live(domain))status=EFI_ABORTED;
	else{
		for(list*l=list_first(domain->protocols);l;l=list_next(l)){
			container_val(entry,l,efi_protocol_entry,node);
			if(memcmp(&entry->guid,guid,sizeof(*guid)))continue;
			total++;
		}
		if(total>capacity)status=EFI_BUFFER_TOO_SMALL;
		else{
			size_t at=0;
			for(list*l=list_first(domain->protocols);l;l=list_next(l)){
				container_val(entry,l,efi_protocol_entry,node);
				if(memcmp(&entry->guid,guid,sizeof(*guid)))continue;
				views[at++]=(efi_protocol_view){entry->handle,entry->interface,entry->sequence};
			}
		}
	}
	*count=total;
	mutex_unlock(&domain->protocol_lock);
	return status;
}

void efi_protocol_signal_locked(efi_domain*domain,const efi_guid*guid){
	for(list*l=list_first(domain->protocol_notifications);l;l=list_next(l)){
		container_val(notification,l,efi_protocol_notify_entry,node);
		if(!memcmp(&notification->guid,guid,sizeof(*guid)))(void)efi_event_signal(domain,notification->event);
	}
}

static bool domain_address(const efi_domain*domain,uintn_t address){
	uintn_t base=mm_pinned_phys(domain->memory);
	return address>=base&&address-base<mm_pinned_size(domain->memory);
}

bool efi_protocol_live(efi_domain*domain){
	return __atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE;
}

static list**bucket(efi_domain*domain,uintn_t handle){
	/* Handles are page-aligned Runtime addresses. */
	uintn_t key=handle>>12;
	return &domain->protocol_buckets[(key^(key>>6)^(key>>12))&(EFI_PROTOCOL_BUCKETS-1)];
}

void efi_protocol_link_locked(efi_domain*domain,efi_protocol_entry*entry){
	list_obj_add(&domain->protocols,&entry->node);
	list_obj_add(bucket(domain,entry->handle),&entry->bucket_node);
}

void efi_protocol_unlink_locked(efi_domain*domain,efi_protocol_entry*entry){
	list_obj_strip(&domain->protocols,&entry->node);
	list_obj_strip(bucket(domain,entry->handle),&entry->bucket_node);
}

efi_protocol_entry*efi_protocol_find_locked(efi_domain*domain,uintn_t handle,const efi_guid*guid){
	for(list*l=list_first(*bucket(domain,handle));l;l=list_next(l)){
		efi_protocol_entry*entry=container_of(l,efi_protocol_entry,bucket_node);
		if(entry->handle==handle&&(!guid||!memcmp(&entry->guid,guid,sizeof(*guid))))return entry;
	}
	return NULL;
}

bool efi_protocol_has_handle_locked(efi_domain*domain,uintn_t handle){
	return handle&&efi_protocol_find_locked(domain,handle,NULL)!=NULL;
}

void efi_protocol_touch_handle_locked(efi_domain*domain,uintn_t handle,uint64_t sequence){
	for(list*l=list_first(*bucket(domain,handle));l;l=list_next(l)){
		efi_protocol_entry*entry=container_of(l,efi_protocol_entry,bucket_node);
		if(entry->handle==handle)entry->handle_sequence=sequence;
	}
}

void efi_protocol_entry_free(efi_protocol_entry*entry){
	if(!entry)return;
	free(entry->path);
	mm_slab_free(entry);
}

efi_status efi_protocol_entry_new(efi_domain*domain,const efi_protocol_binding*pair,efi_protocol_entry**result){
	uint8_t byte;
	if(pair->interface&&!domain_address(domain,pair->interface)&&mm_copy_from_user(domain->mm,&byte,pair->interface,sizeof(byte)))
		return EFI_INVALID_PARAMETER;
	efi_protocol_entry*entry;
	if(!(entry=mm_slab_alloc_flags(sizeof(*entry),0)))return EFI_OUT_OF_RESOURCES;
	memset(entry,0,sizeof(*entry));
	entry->guid=pair->guid;
	entry->interface=pair->interface;
	if(pair->interface&&!memcmp(&pair->guid,&gEfiDevicePathProtocolGuid,sizeof(pair->guid))){
		efi_status status=efi_protocol_read_path(domain,pair->interface,&entry->path,&entry->path_size);
		if(status!=EFI_SUCCESS){
			efi_protocol_entry_free(entry);
			return status;
		}
	}
	*result=entry;
	return EFI_SUCCESS;
}

bool efi_protocol_backing_alias_locked(
	efi_domain*domain,uintn_t backing,size_t pages,
	efi_protocol_entry*const*ignored,size_t ignored_count
){
	if(!backing||!pages||pages>UINTN_MAX/PAGE_SIZE||
		backing>UINTN_MAX-pages*PAGE_SIZE)return true;
	uintn_t end=backing+pages*PAGE_SIZE;
	for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		bool skip=false;
		for(size_t i=0;i<ignored_count;i++)if(ignored[i]==entry){
			skip=true;
			break;
		}
		if(!skip&&entry->interface>=backing&&entry->interface<end)return true;
	}
	return false;
}

static bool efi_protocol_backing_alias_except_handle_locked(
	efi_domain*domain,uintn_t backing,size_t pages,uintn_t handle
){
	if(!handle)return false;
	if(!backing||!pages||pages>UINTN_MAX/PAGE_SIZE||
		backing>UINTN_MAX-pages*PAGE_SIZE)return true;
	uintn_t end=backing+pages*PAGE_SIZE;
	for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(entry->handle==handle)continue;
		if(entry->interface>=backing&&entry->interface<end)return true;
	}
	return false;
}

bool efi_protocol_interface_retiring_locked(efi_domain*domain,uintn_t interface){
	if(!interface)return false;
	for(list*l=list_first(domain->protocol_retired);l;l=list_next(l)){
		container_val(range,l,efi_protocol_retired_range,node);
		if(range->pages<=UINTN_MAX/PAGE_SIZE&&
			range->address<=UINTN_MAX-range->pages*PAGE_SIZE&&
			interface>=range->address&&interface<range->address+range->pages*PAGE_SIZE)
			return true;
		for(list*g=list_first(range->guards);g;g=list_next(g)){
			container_val(guard,g,efi_protocol_retired_guard,node);
			if(guard->pages<=UINTN_MAX/PAGE_SIZE&&
				guard->address<=UINTN_MAX-guard->pages*PAGE_SIZE&&
				interface>=guard->address&&
				interface<guard->address+guard->pages*PAGE_SIZE)
				return true;
		}
	}
	return false;
}

static bool pending_remove_handle_locked(efi_domain*domain,uintn_t handle);

static bool retired_range_busy_locked(efi_domain*domain,efi_protocol_retired_range*range){
	for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(entry->handle==range->address&&pending_remove_handle_locked(domain,entry->handle))continue;
		if(entry->interface>=range->address&&entry->interface<
			range->address+range->pages*PAGE_SIZE)return true;
	}
	for(list*g=list_first(range->guards);g;g=list_next(g)){
		container_val(guard,g,efi_protocol_retired_guard,node);
		for(list*l=list_first(domain->protocols);l;l=list_next(l)){
			container_val(entry,l,efi_protocol_entry,node);
			if(entry->handle==guard->address&&pending_remove_handle_locked(domain,entry->handle))continue;
			if(entry->interface>=guard->address&&entry->interface<
				guard->address+guard->pages*PAGE_SIZE)return true;
		}
	}
	return false;
}

static efi_protocol_retired_range*find_retired_range_locked(
	efi_domain*domain,uintn_t address,size_t pages
){
	for(list*l=list_first(domain->protocol_retired);l;l=list_next(l)){
		container_val(range,l,efi_protocol_retired_range,node);
		if(range->address==address&&range->pages==pages)return range;
	}
	return NULL;
}

static void free_retired_guards(efi_protocol_retired_range*range){
	list*l;
	while((l=list_first(range->guards))){
		efi_protocol_retired_guard*guard=container_of(
			l,efi_protocol_retired_guard,node
		);
		list_obj_strip(&range->guards,&guard->node);
		free(guard);
	}
}

static void queue_pending_remove_locked(efi_domain*domain,uintn_t handle){
	if(!handle)return;
	for(list*l=list_first(domain->protocol_pending_removes);l;l=list_next(l)){
		container_val(pending,l,efi_protocol_pending_remove,node);
		if(pending->handle==handle)return;
	}
	efi_protocol_pending_remove*pending=zalloc(sizeof(*pending));
	if(!pending)return;
	pending->handle=handle;
	list_obj_add(&domain->protocol_pending_removes,&pending->node);
}

static void queue_owned_pending_remove_locked(efi_domain*domain,uintn_t handle){
	for(list*l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(entry->handle==handle&&entry->owned_handle){
			queue_pending_remove_locked(domain,handle);
			return;
		}
	}
}

static bool pending_remove_handle_locked(efi_domain*domain,uintn_t handle){
	for(list*l=list_first(domain->protocol_pending_removes);l;l=list_next(l)){
		container_val(pending,l,efi_protocol_pending_remove,node);
		if(pending->handle==handle)return true;
	}
	return false;
}

void efi_protocol_queue_remove_handle(efi_domain*domain,uintn_t handle){
	if(!domain||!handle)return;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	queue_pending_remove_locked(domain,handle);
	mutex_unlock(&domain->protocol_lock);
}

static void retry_pending_removes(efi_domain*domain){
	if(domain->protocol_retrying_removes)return;
	domain->protocol_retrying_removes=true;
	size_t limit=0;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	for(list*l=list_first(domain->protocol_pending_removes);l;l=list_next(l))limit++;
	mutex_unlock(&domain->protocol_lock);
	for(size_t attempt=0;attempt<limit;attempt++){
		efi_protocol_pending_remove*pending=NULL;
		mutex_lock_uninterruptible(&domain->protocol_lock);
		if(list_first(domain->protocol_pending_removes)){
			list*l=list_first(domain->protocol_pending_removes);
			pending=container_of(l,efi_protocol_pending_remove,node);
			list_obj_strip(&domain->protocol_pending_removes,&pending->node);
		}
		mutex_unlock(&domain->protocol_lock);
		if(!pending)break;
		/* Still aliased: keep it for a later pass, whoever owns the handle. */
		if(efi_protocol_remove_handle(domain,pending->handle)==EFI_ACCESS_DENIED)
			efi_protocol_queue_remove_handle(domain,pending->handle);
		free(pending);
	}
	domain->protocol_retrying_removes=false;
}

efi_status efi_protocol_retire_locked(
	efi_domain*domain,efi_protocol_retired_range*range,uintn_t address,size_t pages
){
	if(!domain||!range||!address||!pages)return EFI_INVALID_PARAMETER;
	if(find_retired_range_locked(domain,address,pages)||
		efi_protocol_interface_retiring_locked(domain,address))return EFI_ACCESS_DENIED;
	range->address=address;
	range->pages=pages;
	range->deferred=false;
	range->releasing=false;
	list_obj_add(&domain->protocol_retired,&range->node);
	return EFI_SUCCESS;
}

static efi_status release_retired_range(efi_domain*domain,efi_protocol_retired_range*range){
	efi_status status=EFI_ABORTED;
	mutex_lock_uninterruptible(&domain->lock);
	if(efi_protocol_live(domain))status=efi_release_owned_locked(
		domain,range->address,range->pages
	);
	mutex_unlock(&domain->lock);
	/* Relisting a failed range would make the deferred pass retry it forever. */
	if(status!=EFI_SUCCESS&&status!=EFI_ABORTED)log_warn(
		"cannot release %zu retired pages at %#llx: %#llx",range->pages,
		(unsigned long long)range->address,(unsigned long long)status
	);
	mutex_lock_uninterruptible(&domain->protocol_lock);
	list_obj_strip(&domain->protocol_retired,&range->node);
	mutex_unlock(&domain->protocol_lock);
	free_retired_guards(range);
	free(range);
	return status;
}

void efi_protocol_release_deferred(efi_domain*domain){
	for(;;){
		efi_protocol_retired_range*ready=NULL;
		mutex_lock_uninterruptible(&domain->protocol_lock);
		for(list*l=list_first(domain->protocol_retired);l;l=list_next(l)){
			container_val(range,l,efi_protocol_retired_range,node);
			if(!range->deferred||range->releasing||retired_range_busy_locked(domain,range))continue;
			range->releasing=true;
			ready=range;
			break;
		}
		mutex_unlock(&domain->protocol_lock);
		if(!ready)break;
		(void)release_retired_range(domain,ready);
	}
	/* A pending handle may be the last alias keeping a retired page busy. */
	retry_pending_removes(domain);
}

efi_status efi_protocol_free_owned_node(
	efi_domain*domain,uintn_t address,size_t pages,efi_protocol_retired_range*allocated
){
	mutex_lock_uninterruptible(&domain->protocol_lock);
	efi_protocol_retired_range*range=find_retired_range_locked(domain,address,pages);
	if(range){
		if(range->releasing){
			mutex_unlock(&domain->protocol_lock);
			free(allocated);
			return EFI_ACCESS_DENIED;
		}
		if(retired_range_busy_locked(domain,range)){
			range->deferred=true;
			mutex_unlock(&domain->protocol_lock);
			free(allocated);
			return EFI_ACCESS_DENIED;
		}
		range->releasing=true;
		mutex_unlock(&domain->protocol_lock);
		free(allocated);
		return release_retired_range(domain,range);
	}
	if(!efi_protocol_live(domain)){
		mutex_unlock(&domain->protocol_lock);
		free(allocated);
		return EFI_ABORTED;
	}
	if(efi_protocol_interface_retiring_locked(domain,address)){
		mutex_unlock(&domain->protocol_lock);
		free(allocated);
		return EFI_ACCESS_DENIED;
	}
	allocated->address=address;
	allocated->pages=pages;
	if(efi_protocol_backing_alias_locked(domain,address,pages,NULL,0)){
		allocated->deferred=true;
		list_obj_add(&domain->protocol_retired,&allocated->node);
		mutex_unlock(&domain->protocol_lock);
		return EFI_ACCESS_DENIED;
	}
	/* Stay listed until the page is gone, so nobody installs an interface in it. */
	allocated->releasing=true;
	list_obj_add(&domain->protocol_retired,&allocated->node);
	mutex_unlock(&domain->protocol_lock);
	return release_retired_range(domain,allocated);
}

efi_status efi_protocol_free_owned_guarded(efi_domain*domain,uintn_t address,size_t pages){
	if(!domain||!address||!pages)return EFI_INVALID_PARAMETER;
	efi_protocol_retired_range*allocated=zalloc(sizeof(*allocated));
	if(!allocated)return EFI_OUT_OF_RESOURCES;
	return efi_protocol_free_owned_node(domain,address,pages,allocated);
}

efi_status efi_protocol_defer_owned_free_many(
	efi_domain*domain,uintn_t address,size_t pages,const uintn_t*guards,size_t guard_count
){
	if(!domain||!address||!pages||pages>UINTN_MAX/PAGE_SIZE||
		address>UINTN_MAX-pages*PAGE_SIZE||(!guards&&guard_count))
		return EFI_INVALID_PARAMETER;
	efi_protocol_retired_range*range=zalloc(sizeof(*range));
	if(!range)return EFI_OUT_OF_RESOURCES;
	range->address=address;
	range->pages=pages;
	range->deferred=true;
	for(size_t i=0;i<guard_count;i++){
		if(!guards[i])continue;
		efi_protocol_retired_guard*guard=zalloc(sizeof(*guard));
		if(!guard){
			free_retired_guards(range);
			free(range);
			return EFI_OUT_OF_RESOURCES;
		}
		guard->address=guards[i];
		guard->pages=1;
		list_obj_add(&range->guards,&guard->node);
	}
	mutex_lock_uninterruptible(&domain->protocol_lock);
	efi_protocol_retired_range*existing=find_retired_range_locked(
		domain,address,pages
	);
	if(existing){
		if(existing->releasing){
			mutex_unlock(&domain->protocol_lock);
			free_retired_guards(range);
			free(range);
			return EFI_ACCESS_DENIED;
		}
		list*l;
		while((l=list_first(range->guards))){
			efi_protocol_retired_guard*guard=container_of(
				l,efi_protocol_retired_guard,node
			);
			list_obj_strip(&range->guards,&guard->node);
			list_obj_add(&existing->guards,&guard->node);
		}
		existing->deferred=true;
		mutex_unlock(&domain->protocol_lock);
		free(range);
		return EFI_SUCCESS;
	}
	if(efi_protocol_interface_retiring_locked(domain,address)){
		mutex_unlock(&domain->protocol_lock);
		free_retired_guards(range);
		free(range);
		return EFI_ACCESS_DENIED;
	}
	if(!efi_protocol_live(domain)){
		mutex_unlock(&domain->protocol_lock);
		free_retired_guards(range);
		free(range);
		return EFI_ABORTED;
	}
	list_obj_add(&domain->protocol_retired,&range->node);
	mutex_unlock(&domain->protocol_lock);
	return EFI_SUCCESS;
}

efi_status efi_protocol_defer_owned_free(
	efi_domain*domain,uintn_t address,size_t pages,uintn_t guard_address,size_t guard_pages
){
	if(guard_pages!=1)return EFI_INVALID_PARAMETER;
	return efi_protocol_defer_owned_free_many(
		domain,address,pages,&guard_address,guard_address?1:0
	);
}

efi_status efi_protocol_install(efi_domain*domain,uintn_t*handle,const efi_guid*guid,uintn_t interface,bool create){
	if(!guid)return EFI_INVALID_PARAMETER;
	efi_protocol_binding pair={.guid=*guid,.interface=interface};
	return efi_protocol_install_many(domain,handle,&pair,1,create,false,NULL,NULL);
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
	if((l=list_first(*bucket(domain,handle))))do{
		efi_protocol_entry*entry=container_of(l,efi_protocol_entry,bucket_node);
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
	efi_protocol_entry*prepared=NULL;
	if(!domain||!guid)return EFI_INVALID_PARAMETER;
	efi_protocol_binding pair={.guid=*guid,.interface=old};
	if(remove)return efi_protocol_uninstall_many(domain,handle,&pair,1);
	pair.interface=replacement;
	if((status=efi_protocol_entry_new(domain,&pair,&prepared))!=EFI_SUCCESS)return status;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain)){
		status=EFI_ABORTED;
		goto done;
	}
	if(!efi_protocol_has_handle_locked(domain,handle)){
		status=EFI_INVALID_PARAMETER;
		goto done;
	}
	if(efi_protocol_interface_retiring_locked(domain,replacement)){
		status=EFI_ACCESS_DENIED;
		goto done;
	}
	efi_protocol_entry*entry=efi_protocol_find_locked(domain,handle,guid);
	if(!entry||entry->interface!=old){
		status=EFI_NOT_FOUND;
		goto done;
	}
	if(efi_protocol_open_busy_locked(entry)){
		status=EFI_ACCESS_DENIED;
		goto done;
	}
	size_t retained=domain->protocol_path_bytes-entry->path_size;
	if(domain->protocol_sequence==UINT64_MAX||prepared->path_size>EFI_PROTOCOL_PATH_LIMIT-retained){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	efi_protocol_open_clear_locked(domain,entry);
	free(entry->path);
	entry->path=prepared->path;
	entry->path_size=prepared->path_size;
	prepared->path=NULL;
	domain->protocol_path_bytes=retained+entry->path_size;
	entry->interface=replacement;
	entry->sequence=++domain->protocol_sequence;
	efi_protocol_touch_handle_locked(domain,handle,domain->protocol_sequence);
	efi_protocol_signal_locked(domain,guid);
	status=EFI_SUCCESS;
done:
	mutex_unlock(&domain->protocol_lock);
	efi_protocol_entry_free(prepared);
	if(status==EFI_SUCCESS)efi_protocol_observers_notify(domain,guid);
	return status;
}

efi_status efi_protocol_remove_binding(efi_domain *domain, uintn_t handle,
					 const efi_protocol_binding *pair){
	return efi_protocol_remove_binding_guarded(domain,handle,pair,0,0);
}

efi_status efi_protocol_remove_binding_guarded(
	efi_domain *domain, uintn_t handle, const efi_protocol_binding *pair,
	uintn_t backing, size_t pages
){
	efi_protocol_entry *entry, *remaining;
	efi_protocol_retired_range*retirement=NULL,*owned_node=NULL;
	bool owned = false;
	efi_status status;

	if (!domain || !handle || !pair || (backing && !pages) || (!backing && pages))
		return EFI_INVALID_PARAMETER;
	if(backing&&!(retirement=zalloc(sizeof(*retirement))))return EFI_OUT_OF_RESOURCES;
	/* Prepared outside the lock; only the last binding of an owned handle cannot do without. */
	owned_node=zalloc(sizeof(*owned_node));
	mutex_lock_uninterruptible(&domain->protocol_lock);
	entry = efi_protocol_find_locked(domain, handle, &pair->guid);
	if (!entry) {
		status = backing&&efi_protocol_backing_alias_locked(
			domain,backing,pages,NULL,0
		)?EFI_ACCESS_DENIED:EFI_NOT_FOUND;
		goto done;
	}
	if (entry->interface != pair->interface) {
		status = EFI_ACCESS_DENIED;
		goto done;
	}
	if (backing&&efi_protocol_backing_alias_locked(
		domain,backing,pages,&entry,1
	)){
		status = EFI_ACCESS_DENIED;
		goto done;
	}
	if(!owned_node&&entry->owned_handle){
		bool last=true;
		for(list*l=list_first(*bucket(domain,handle));l;l=list_next(l)){
			container_val(candidate,l,efi_protocol_entry,bucket_node);
			if(candidate!=entry&&candidate->handle==handle){
				last=false;
				break;
			}
		}
		if(last){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
	}
	if(backing&&efi_protocol_retire_locked(
		domain,retirement,backing,pages
	)!=EFI_SUCCESS){
		status=EFI_ACCESS_DENIED;
		goto done;
	}
	if(backing)retirement=NULL;
	{
		efi_protocol_unlink_locked(domain, entry);
		domain->protocol_count--;
		domain->protocol_path_bytes -= entry->path_size;
		efi_protocol_open_clear_locked(domain, entry);
		owned = entry->owned_handle;
		remaining = efi_protocol_find_locked(domain, handle, NULL);
		if (remaining) {
			if (owned)
				remaining->owned_handle = true;
			owned = false;
		} else {
			efi_protocol_drop_opens_locked(domain, handle);
		}
		if (domain->protocol_sequence != UINT64_MAX)
			efi_protocol_touch_handle_locked(domain, handle,
						 ++domain->protocol_sequence);
	status = EFI_SUCCESS;
	}
done:
	mutex_unlock(&domain->protocol_lock);
	free(retirement);
	bool removed=status==EFI_SUCCESS;
	if(removed){
		efi_protocol_entry_free(entry);
		entry=NULL;
		efi_protocol_observers_notify(domain,&pair->guid);
	}
	/* The binding is gone either way: an aliased handle page is freed later. */
	if(removed&&owned&&efi_protocol_live(domain)){
		(void)efi_protocol_free_owned_node(domain,handle,1,owned_node);
		owned_node=NULL;
	}
	free(owned_node);
	efi_protocol_release_deferred(domain);
	return status;
}

efi_status efi_protocol_remove_handle(efi_domain*domain,uintn_t handle){
	list*l,*next;
	list*detached=NULL;
	efi_status status=EFI_SUCCESS;
	efi_protocol_retired_range*ranges=NULL;
	size_t range_count=0;
	size_t needed=0;
	bool direct_release=false;
	if(!domain)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(handle)for(l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(entry->handle!=handle)continue;
		if(efi_protocol_backing_alias_except_handle_locked(domain,entry->handle,1,handle)){
			status=EFI_ACCESS_DENIED;
			queue_owned_pending_remove_locked(domain,handle);
			goto done;
		}
	}
	/* A domain teardown owns every handle; aliases are detached together and
	 * must not turn the teardown into a guest-visible access denial. */
	for(l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(!entry->owned_handle||(handle&&entry->handle!=handle))continue;
		if(find_retired_range_locked(domain,entry->handle,1))continue;
		needed++;
	}
	if(needed){
		ranges=calloc(needed,sizeof(*ranges));
		direct_release=!ranges;
	}
	for(l=list_first(domain->protocols);l;l=list_next(l)){
		container_val(entry,l,efi_protocol_entry,node);
		if(!entry->owned_handle||(handle&&entry->handle!=handle))continue;
		if(find_retired_range_locked(domain,entry->handle,1))continue;
		if(!ranges)continue;
		ranges[range_count].address=entry->handle;
		ranges[range_count].pages=1;
		ranges[range_count].releasing=true;
		list_obj_add(&domain->protocol_retired,&ranges[range_count].node);
		range_count++;
	}
	efi_protocol_drop_opens_locked(domain,handle);
	if((l=list_first(domain->protocols)))do{
		next=list_next(l);
		container_val(entry,l,efi_protocol_entry,node);
		if(handle&&entry->handle!=handle)continue;
		efi_protocol_unlink_locked(domain,entry);
		domain->protocol_count--;
		domain->protocol_path_bytes-=entry->path_size;
		efi_protocol_open_clear_locked(domain,entry);
		list_obj_add(&detached,&entry->node);
	}while((l=next));
done:
	mutex_unlock(&domain->protocol_lock);
	if(status!=EFI_SUCCESS){
		free(ranges);
		return status;
	}
	for(size_t i=0;i<range_count;i++){
		mutex_lock_uninterruptible(&domain->lock);
		efi_status release=EFI_SUCCESS;
		if(efi_protocol_live(domain))release=efi_release_owned_locked(domain,ranges[i].address,1);
		mutex_unlock(&domain->lock);
		if(release!=EFI_SUCCESS&&status==EFI_SUCCESS)status=release;
		mutex_lock_uninterruptible(&domain->protocol_lock);
		list_obj_strip(&domain->protocol_retired,&ranges[i].node);
		mutex_unlock(&domain->protocol_lock);
	}
	free(ranges);
	bool removed=detached!=NULL;
	while((l=list_first(detached))){
		container_val(entry,l,efi_protocol_entry,node);
		list_obj_strip(&detached,&entry->node);
		if(direct_release&&entry->owned_handle){
			mutex_lock_uninterruptible(&domain->lock);
			efi_status release=efi_protocol_live(domain)?
				efi_release_owned_locked(domain,entry->handle,1):EFI_SUCCESS;
			mutex_unlock(&domain->lock);
			if(release!=EFI_SUCCESS&&status==EFI_SUCCESS)status=release;
		}
		efi_protocol_entry_free(entry);
	}
	if(removed)efi_protocol_observers_notify(domain,NULL);
	efi_protocol_release_deferred(domain);
	retry_pending_removes(domain);
	return status;
}

efi_status efi_protocol_view_first(efi_domain*domain,const efi_guid*guid,efi_protocol_view*view){
	efi_status status=EFI_NOT_FOUND;
	list*l;
	if(!domain||!guid||!view)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if((l=list_first(domain->protocols)))do{
		container_val(entry,l,efi_protocol_entry,node);
		if(memcmp(&entry->guid,guid,sizeof(*guid)))continue;
		*view=(efi_protocol_view){entry->handle,entry->interface,entry->sequence};
		status=EFI_SUCCESS;
		break;
	}while((l=list_next(l)));
done:
	mutex_unlock(&domain->protocol_lock);
	return status;
}

efi_status efi_protocol_first(efi_domain*domain,const efi_guid*guid,uintn_t*interface){
	if(!interface)return EFI_INVALID_PARAMETER;
	efi_protocol_view view;
	efi_status status=efi_protocol_view_first(domain,guid,&view);
	if(status==EFI_SUCCESS)*interface=view.interface;
	return status;
}

size_t efi_protocol_count(efi_domain*domain,const efi_guid*guid){
	size_t count=0;
	if(!domain)return 0;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(efi_protocol_live(domain)){
		if(!guid)count=domain->protocol_count;
		else for(list*l=list_first(domain->protocols);l;l=list_next(l)){
			container_val(entry,l,efi_protocol_entry,node);
			if(!memcmp(&entry->guid,guid,sizeof(*guid)))count++;
		}
	}
	mutex_unlock(&domain->protocol_lock);
	return count;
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

efi_status efi_protocol_guids(efi_domain*domain,uintn_t handle,efi_guid*guids,size_t capacity,size_t*count){
	if(!domain||!count||(capacity&&!guids))return EFI_INVALID_PARAMETER;
	efi_status status=EFI_SUCCESS;
	size_t total=0;
	mutex_lock_uninterruptible(&domain->protocol_lock);
	if(!efi_protocol_live(domain))status=EFI_ABORTED;
	else{
		for(list*l=list_first(domain->protocols);l;l=list_next(l)){
			container_val(entry,l,efi_protocol_entry,node);
			if(entry->handle!=handle)continue;
			if(total<capacity)guids[total]=entry->guid;
			total++;
		}
		if(!total)status=EFI_INVALID_PARAMETER;
		else if(total>capacity)status=EFI_BUFFER_TOO_SMALL;
	}
	*count=total;
	mutex_unlock(&domain->protocol_lock);
	return status;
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

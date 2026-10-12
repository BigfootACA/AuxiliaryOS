/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/mm/inventory-capture.h>
#include<kernel/core/irq.h>
#include<platform.h>

void mm_inventory_capture_end(mm_inventory_capture_guard*guard){
	if(!guard||!guard->held)return;
	while(guard->acquired){
		initdata_item*item=initdata_get_item(--guard->acquired);
		if(item->type==INITDATA_MM_INVENTORY_LOCK)spinlock_unlock(item->value);
	}
	guard->held=false;
	irq_restore(guard->irq_flags);
}

bool mm_inventory_capture_begin(mm_inventory_capture_guard*guard){
	if(!guard)return false;
	*guard=(mm_inventory_capture_guard){.irq_flags=irq_save(),.held=true};
	FOREACH_INITDATA(INITDATA_MM_INVENTORY_LOCK,item){
		if(spinlock_trylock(item.data->value)){
			mm_inventory_capture_end(guard);
			return false;
		}
		guard->acquired=item.i+1;
	}
	/* A writer may already be pending behind one of these locks. Its
	 * write_end changes this key, so EBS rejects it after the writer runs.
	 * All classification data nevertheless describe this single instant. */
	guard->version=mm_inventory_version();
	return true;
}

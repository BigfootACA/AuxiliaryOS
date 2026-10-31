/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-address-metadata-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/mm/page-range.h>
#include<kernel/mm/pinned-range.h>
#include"../../mm/page_alloc/page-allocator-private.h"
#include"../../uefi/domain/domain-private.h"

#define PRESSURE_CLASSES 4U
#define PRESSURE_LIMIT 2048U

typedef enum metadata_case{
	METADATA_RANGE,
	METADATA_COMPACT_RANGE,
	METADATA_PINNED,
	METADATA_COMPACT_PINNED,
	METADATA_EFI,
	METADATA_CASE_COUNT,
}metadata_case;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool exhaust_small_caches(void**held,size_t*count){
	for(unsigned class=0;class<PRESSURE_CLASSES;class++){
		page*fresh=NULL;
		unsigned i=0;
		for(;i<PRESSURE_LIMIT;i++){
			void*object=mm_slab_alloc_flags((size_t)16<<class,0);
			if(!object)return false;
			held[(*count)++]=object;
			page*p=virt_to_page(object);
			if(!p||!(p->flags&PAGE_FLAG_SLAB))return false;
			/* A completely empty slab is returned to the buddy allocator.
			 * Seeing its first object therefore identifies a new slab, after
			 * the old partial list was drained. Fill that page as well. */
			if(p->inuse==1)fresh=p;
			if(p==fresh&&p->inuse==p->objects)break;
		}
		if(i==PRESSURE_LIMIT)return false;
	}
	return true;
}

static uintn_t next_buddy_frame(void){
	uintn_t physical=0,flags=spinlock_lock_irqsave(&page_lock);
	for(unsigned order=0;order<MAX_ORDER&&!physical;order++){
		for(unsigned nid=0;nid<mm_zone_count&&!physical;nid++){
			for(list*l=mm_zones[nid].free_area[order].head;l;l=list_next(l)){
				page*p=container_of(l,page,node);
				if(block_overlaps_compaction(p,order))continue;
				physical=page_to_phys(p);
				break;
			}
		}
	}
	spinlock_unlock_irqrestore(&page_lock,flags);
	return physical;
}

static void exercise(metadata_case operation){
	void**held=calloc(PRESSURE_CLASSES*PRESSURE_LIMIT,sizeof(*held));
	efi_domain*domain=NULL;
	if(operation==METADATA_EFI)domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	if(!check(held&&(operation!=METADATA_EFI||domain),"prepare isolated metadata pressure storage and Runtime"))goto done;
	size_t count=0;
	bool owned=false,released=false;
	uintn_t retained=0;
	if(domain)mutex_lock_uninterruptible(&domain->lock);
	/* Keep local IRQ consumers from replenishing the caches or taking the
	 * selected frame. Acquire the private domain's mutex before masking IRQs;
	 * the exact allocation and its metadata growth are non-reclaiming. */
	uintn_t irqs=irq_save();
	bool pressured=exhaust_small_caches(held,&count);
	uintn_t target=pressured?next_buddy_frame():0;
	if(target){
		mm_page_range_request request={
			.pages=1,
			.minimum=target,
			.maximum=target+PAGE_SIZE-1,
			.alignment_pages=1,
			.policy=MM_PAGE_RANGE_EXACT,
		};
		switch(operation){
			case METADATA_RANGE:case METADATA_COMPACT_RANGE:{
				mm_page_range*range;
				if(operation==METADATA_RANGE)range=mm_page_range_alloc(&request);
				else range=mm_page_range_alloc_compact(&request);
				owned=range&&mm_page_range_phys(range)==target;
				mm_page_range_unref(range);
				break;
			}
			case METADATA_PINNED:case METADATA_COMPACT_PINNED:{
				mm_pinned_region*region;
				if(operation==METADATA_PINNED)region=mm_pinned_alloc_range(&request);
				else region=mm_pinned_alloc_range_compact(&request);
				owned=region&&mm_pinned_phys(region)==target;
				mm_pinned_unref(region);
				break;
			}
			case METADATA_EFI:{
				uintn_t address=target;
				efi_status status=efi_allocate_locked(domain,allocate_address,efi_loader_data,1,
					EFI_ALLOCATION_PAGES,VM_READ|VM_WRITE,&address);
				owned=status==EFI_SUCCESS&&address==target;
				if(status==EFI_SUCCESS)retained=address;
				break;
			}
			default:break;
		}
		page*p=phys_to_page(target);
		released=p&&(p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL));
	}
	irq_restore(irqs);
	if(domain)mutex_unlock(&domain->lock);
	if(retained){
		owned=efi_domain_free_pages(domain,retained,1)==EFI_SUCCESS&&owned;
		(void)efi_domain_destroy(domain);
		page*p=phys_to_page(retained);
		released=p&&(p->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL));
	}
	check(pressured&&target,"exhaust small-object caches and select the allocator's next free frame");
	check(owned,"exact page acquisition precedes token, pinned-region and EFI arena metadata growth");
	check(released,"release returns the requested frame without retaining metadata inside it");
	for(size_t i=0;i<count;i++)mm_slab_free(held[i]);
done:
	free(held);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

static int metadata_selftest(void){
	passed=failed=0;
	for(metadata_case operation=METADATA_RANGE;operation<METADATA_CASE_COUNT;operation++)exercise(operation);
	log_info("EFI address metadata self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_address_metadata,"efi-address-metadata","exact address allocation under slab pressure",metadata_selftest,SELFTEST_DEFAULT);

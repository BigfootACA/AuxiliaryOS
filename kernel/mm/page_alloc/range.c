/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"page-allocator-private.h"
#include"page-range-private.h"
#include<kernel/mm/page-range.h>
#include<kernel/mm/inventory.h>
#include<kernel/mm/lmk.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>

/* At 4 KiB page alignment, 2^18 candidate starts span 1 GiB. */
#define MM_COMPACT_ANY_MAX_WINDOWS (1U<<18)
#define MM_COMPACT_ANY_MAX_ATTEMPTS 32U

struct mm_page_range{
	uintn_t start;
	size_t pages;
	unsigned refs;
};

static page*free_head(uintn_t pfn){
	page*target=mm_pfn_to_page_any(pfn);
	if(!target||!(target->properties&PAGE_PROP_MANAGED)||!(target->flags&(PAGE_FLAG_FREE|PAGE_FLAG_FREE_TAIL)))return NULL;
	for(unsigned order=0;order<MAX_ORDER;order++){
		uintn_t start=pfn&~((UL(1)<<order)-1);
		page*head=mm_pfn_to_page_any(start);
		if(head&&head->section_id==target->section_id&&(head->flags&PAGE_FLAG_FREE)&&head->order==order)return head;
	}
	return NULL;
}

static bool claimable(uintn_t first,size_t pages,struct page_fault_report*report){
	uintn_t end=first+pages;
	for(uintn_t cursor=first;cursor<end;){
		page*head=free_head(cursor);
		if(!head||block_overlaps_compaction(head,head->order))return false;
		if(!page_poison_check(head,head->order,report))return false;
		cursor=MIN(end,head->pfn+(UL(1)<<head->order));
	}
	return true;
}

static bool aligned_first(uintn_t value,size_t alignment,uintn_t*out){
	uintn_t mask=alignment-1;
	if(value>UINTN_MAX-mask)return false;
	*out=(value+mask)&~mask;
	return true;
}

static bool choose_range(
	const mm_page_range_request*request,uintn_t first,uintn_t end,
	uintn_t*chosen,struct page_fault_report*report
){
	if(request->policy==MM_PAGE_RANGE_EXACT){
		if(!claimable(first,request->pages,report))return false;
		*chosen=first;
		return true;
	}
	bool found=false;
	for(unsigned order=MAX_ORDER;order--;)for(unsigned nid=0;nid<mm_zone_count;nid++){
		mm_zone*zone=&mm_zones[nid];
		for(list*l=zone->free_area[order].head;l;l=list_next(l)){
			page*head=container_of(l,page,node);
			uintn_t block_end=head->pfn+(UL(1)<<order),candidate;
			if(block_end<=first||head->pfn>=end||block_overlaps_compaction(head,order))continue;
			if(request->policy==MM_PAGE_RANGE_LAST){
				uintn_t last=MIN(end,block_end);
				if(request->pages>last-first)continue;
				candidate=(last-request->pages)&~(request->alignment_pages-1);
				if(candidate<first||(found&&candidate<=*chosen))continue;
			}else if(!aligned_first(MAX(first,head->pfn),request->alignment_pages,&candidate))continue;
			if(candidate>=end||request->pages>end-candidate)continue;
			if(!claimable(candidate,request->pages,report)){
				if(report->what)return false;
				continue;
			}
			*chosen=candidate;
			found=true;
			if(request->policy==MM_PAGE_RANGE_FIRST)return true;
		}
	}
	return found;
}

static unsigned chunk_order(uintn_t first,size_t pages){
	unsigned order=0;
	page*head=mm_pfn_to_page_any(first);
	while(order+1<MAX_ORDER){
		size_t count=UL(1)<<(order+1);
		if(count>pages||(first&(count-1)))break;
		page*last=mm_pfn_to_page_any(first+count-1);
		if(!last||last->section_id!=head->section_id||last->nid!=head->nid)break;
		order++;
	}
	return order;
}

static void return_unused(uintn_t first,size_t pages){
	while(pages){
		unsigned order=chunk_order(first,pages);
		page*head=mm_pfn_to_page_any(first);
		mm_zone*zone=mm_zone_for_page(head);
		/* Splitting must preserve the original block's boundaries here. */
		mark_free_block_locked(head,order);
		page_poison_fill(head,order);
		spinlock_lock(&zone->lock);
		list_queue_push(&zone->free_area[order],&head->node);
		spinlock_unlock(&zone->lock);
		first+=UL(1)<<order;
		pages-=UL(1)<<order;
	}
}

static void acquire_range(uintn_t first,size_t pages){
	uintn_t end=first+pages,cursor=first;
	mm_inventory_write_begin();
	while(cursor<end){
		page*head=free_head(cursor);
		uintn_t block_end=head->pfn+(UL(1)<<head->order),next=MIN(end,block_end);
		mm_zone*zone=mm_zone_for_page(head);
		spinlock_lock(&zone->lock);
		list_queue_remove(&zone->free_area[head->order],&head->node);
		spinlock_unlock(&zone->lock);
		zone->free_pages-=next-cursor;
		if(head->pfn<cursor)return_unused(head->pfn,cursor-head->pfn);
		if(block_end>next)return_unused(next,block_end-next);
		cursor=next;
	}
	spinlock_lock(&refcount_lock);
	for(size_t index=0;index<pages;index++){
		page*p=mm_pfn_to_page_any(first+index);
		p->flags=PAGE_FLAG_HEAD|PAGE_FLAG_RANGE;
		p->refcount=1;
		p->order=0;
	}
	spinlock_unlock(&refcount_lock);
	free_pages_count-=pages;
	mm_inventory_write_end();
}

static void mark_quarantine_locked(uintn_t first,size_t pages){
	spinlock_lock(&refcount_lock);
	for(size_t index=0;index<pages;index++){
		page*p=mm_pfn_to_page_any(first+index);
		bool uncached=p->flags&PAGE_FLAG_UNCACHED;
		p->flags=PAGE_FLAG_HEAD|PAGE_FLAG_RANGE|PAGE_FLAG_QUARANTINE|
			(uncached?PAGE_FLAG_UNCACHED:0);
		p->refcount=1;
		p->order=0;
		p->cache=NULL;
		p->freelist=NULL;
		p->owner_mm=NULL;
		p->owner_va=0;
		p->user_mappings=p->user_executable_mappings=p->kernel_executable_mappings=0;
	}
	spinlock_unlock(&refcount_lock);
}

/* Remove every currently free page in a window, including pages below the watermark. */
static size_t quarantine_range_locked(uintn_t first,size_t pages){
	uintn_t end=first+pages,cursor=first;
	size_t quarantined=0;
	mm_inventory_write_begin();
	while(cursor<end){
		page*head=free_head(cursor);
		uintn_t next,block_end;
		mm_zone*zone;
		if(!head){
			cursor++;
			continue;
		}
		block_end=head->pfn+(UL(1)<<head->order);
		next=MIN(end,block_end);
		zone=mm_zone_for_page(head);
		spinlock_lock(&zone->lock);
		list_queue_remove(&zone->free_area[head->order],&head->node);
		spinlock_unlock(&zone->lock);
		zone->free_pages-=next-cursor;
		if(head->pfn<cursor)return_unused(head->pfn,cursor-head->pfn);
		mark_quarantine_locked(cursor,next-cursor);
		if(block_end>next)return_unused(next,block_end-next);
		quarantined+=next-cursor;
		cursor=next;
	}
	free_pages_count-=quarantined;
	mm_inventory_write_end();
	return quarantined;
}

size_t mm_page_range_quarantine(uintn_t start,size_t pages){
	uintn_t first;
	uintn_t flags;
	if(!pages||start%PAGE_SIZE||pages>UINTN_MAX/PAGE_SIZE||
		start>UINTN_MAX-pages*PAGE_SIZE){
		SETERR(EINVAL);
		return 0;
	}
	first=start>>PAGE_SIZE_BITS;
	flags=spinlock_lock_irqsave(&page_lock);
	size_t quarantined=quarantine_range_locked(first,pages);
	spinlock_unlock_irqrestore(&page_lock,flags);
	return quarantined;
}

static bool quarantine_page_locked(page*p){
	return p&&(p->flags&PAGE_FLAG_QUARANTINE)&&p->refcount==1&&
		!p->user_mappings&&!p->owner_mm;
}

size_t mm_page_range_release_quarantine(uintn_t start,size_t pages){
	uintn_t first,end,cursor;
	uintn_t flags;
	size_t released=0;
	if(!pages||start%PAGE_SIZE||pages>UINTN_MAX/PAGE_SIZE||
		start>UINTN_MAX-pages*PAGE_SIZE){
		SETERR(EINVAL);
		return 0;
	}
	first=start>>PAGE_SIZE_BITS;
	end=first+pages;
	flags=spinlock_lock_irqsave(&page_lock);
	mm_inventory_write_begin();
	for(cursor=first;cursor<end;){
		page*p=mm_pfn_to_page_any(cursor);
		uintn_t run_start;
		size_t run,remaining;
		if(!quarantine_page_locked(p)){
			cursor++;
			continue;
		}
		run_start=cursor;
		while(cursor<end&&quarantine_page_locked(mm_pfn_to_page_any(cursor)))cursor++;
		run=cursor-run_start;
		remaining=run;
		while(remaining){
			unsigned order=chunk_order(run_start,remaining);
			page*head=mm_pfn_to_page_any(run_start);
			mm_page_free_block_locked(head,order);
			mm_zone_for_page(head)->free_pages+=UL(1)<<order;
			free_pages_count+=UL(1)<<order;
			run_start+=UL(1)<<order;
			remaining-=UL(1)<<order;
			released+=UL(1)<<order;
		}
	}
	mm_inventory_write_end();
	spinlock_unlock_irqrestore(&page_lock,flags);
	return released;
}

bool mm_page_range_is_quarantined(uintn_t phys){
	page*p;
	uintn_t flags;
	if(phys%PAGE_SIZE)return false;
	flags=spinlock_lock_irqsave(&page_lock);
	p=mm_pfn_to_page_any(phys>>PAGE_SIZE_BITS);
	bool quarantined=p&&(p->flags&PAGE_FLAG_QUARANTINE);
	spinlock_unlock_irqrestore(&page_lock,flags);
	return quarantined;
}

static void release_range(uintn_t first,size_t pages){
	struct page_fault_report report={0};
	size_t before,after;
	bool released=false;
	uintn_t irq_flags=spinlock_lock_irqsave(&page_lock);
	before=free_pages_count;
	after=before;
	spinlock_lock(&refcount_lock);
	for(size_t index=0;index<pages;index++){
		page*p=mm_pfn_to_page_any(first+index);
		if(p&&p->flags==(PAGE_FLAG_HEAD|PAGE_FLAG_RANGE)&&p->refcount==1&&!p->user_mappings&&!p->owner_mm)continue;
		report.what="lost physical range ownership or retained a user mapping at release";
		report.phys=(first+index)<<PAGE_SIZE_BITS;
		break;
	}
	spinlock_unlock(&refcount_lock);
	if(!report.what){
		mm_inventory_write_begin();
		uintn_t cursor=first;
		size_t remaining=pages;
		while(remaining){
			unsigned order=chunk_order(cursor,remaining);
			page*head=mm_pfn_to_page_any(cursor);
			mm_page_free_block_locked(head,order);
			mm_zone_for_page(head)->free_pages+=UL(1)<<order;
			cursor+=UL(1)<<order;
			remaining-=UL(1)<<order;
		}
		free_pages_count+=pages;
		after=free_pages_count;
		released=true;
		mm_inventory_write_end();
	}
	spinlock_unlock_irqrestore(&page_lock,irq_flags);
	if(released)mm_lmk_post_free(before,after);
	if(report.what)page_report_panic(&report);
}

static mm_page_range*publish_range(uintn_t first,size_t pages){
	/* The token's slab may grow from the same buddy lists. Claim the caller's
	 * physical run before allocating that metadata, then unwind a failed token
	 * allocation through exactly the ordinary last-reference release path. */
	mm_page_range*range=mm_slab_alloc_flags(sizeof(*range),0);
	if(!range){
		release_range(first,pages);
		EPRET(ENOMEM);
	}
	*range=(mm_page_range){.start=first,.pages=pages,.refs=1};
	return range;
}

mm_page_range*mm_page_range_alloc(const mm_page_range_request*request){
	if(!request||!request->pages||request->pages>SIZE_MAX/PAGE_SIZE||request->minimum>request->maximum)EPRET(EINVAL);
	if(!request->alignment_pages||(request->alignment_pages&(request->alignment_pages-1)))EPRET(EINVAL);
	if((unsigned)request->policy>=MM_PAGE_RANGE_POLICY_COUNT)EPRET(EINVAL);
	uintn_t first=request->minimum>>PAGE_SIZE_BITS,end=(request->maximum>>PAGE_SIZE_BITS)+1;
	if(request->minimum%PAGE_SIZE)first++;
	if(request->maximum%PAGE_SIZE!=PAGE_SIZE-1)end--;
	if(request->policy==MM_PAGE_RANGE_EXACT&&(request->minimum%PAGE_SIZE||(first&(request->alignment_pages-1))))EPRET(EINVAL);
	if(first>=end||request->pages>end-first)EPRET(EINVAL);
	struct page_fault_report report={0};
	uintn_t selected=0,irq_flags=spinlock_lock_irqsave(&page_lock);
	bool found=free_pages_count>=request->pages&&free_pages_count-request->pages>=page_watermarks.min;
	if(found)found=choose_range(request,first,end,&selected,&report);
	if(found)acquire_range(selected,request->pages);
	spinlock_unlock_irqrestore(&page_lock,irq_flags);
	if(!found){
		if(report.what)page_report_panic(&report);
		EPRET(ENOMEM);
	}
	return publish_range(selected,request->pages);
}

size_t mm_page_range_claim_free(uintn_t start,size_t pages,uint64_t*map){
	if(!map||!pages||start%PAGE_SIZE||start>UINTN_MAX-pages*PAGE_SIZE)return 0;
	memzero(map,(pages+63)/64*sizeof(*map));
	struct page_fault_report report={0};
	uintn_t first=start>>PAGE_SIZE_BITS,end=first+pages,cursor=first;
	size_t claimed=0;
	/* One hold of the allocator lock: nothing else takes a page of the window meanwhile. */
	uintn_t irq_flags=spinlock_lock_irqsave(&page_lock);
	while(cursor<end){
		page*head=free_head(cursor);
		if(!head||block_overlaps_compaction(head,head->order)||!page_poison_check(head,head->order,&report)){
			if(report.what)break;
			cursor++;
			continue;
		}
		uintn_t next=MIN(end,head->pfn+(UL(1)<<head->order));
		size_t count=next-cursor;
		if(free_pages_count<count||free_pages_count-count<page_watermarks.min){
			cursor=next;
			continue;
		}
		acquire_range(cursor,count);
		for(uintn_t pfn=cursor;pfn<next;pfn++)map[(pfn-first)/64]|=UINT64_C(1)<<((pfn-first)%64);
		claimed+=count;
		cursor=next;
	}
	spinlock_unlock_irqrestore(&page_lock,irq_flags);
	if(report.what)page_report_panic(&report);
	return claimed;
}

mm_page_range*mm_page_range_adopt_claimed(uintn_t start,size_t pages){
	if(!pages||start%PAGE_SIZE)EPRET(EINVAL);
	return publish_range(start>>PAGE_SIZE_BITS,pages);
}

static mm_page_range*finish_compact_range(
	const mm_page_range_request*request,uintn_t first,uint64_t deadline
){
	int error;
	while((error=mm_compact_migrate_range(first,request->pages))==EBUSY&&timer_read_milliseconds()<deadline)
		task_msleep(1);
	struct page_fault_report report={0};
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	bool isolated=compact_active&&compact_start_pfn==first&&compact_end_pfn==first+request->pages;
	bool found=false;
	if(isolated){
		/* All ordinary allocators excluded this interval during migration.
		 * Drop that exclusion only while page_lock protects the final claim. */
		compact_active=false;
		bool enough=free_pages_count>=request->pages&&free_pages_count-request->pages>=page_watermarks.min;
		if(!error&&enough&&claimable(first,request->pages,&report)){
			acquire_range(first,request->pages);
			found=true;
		}
		compact_start_pfn=compact_end_pfn=0;
	}
	spinlock_unlock_irqrestore(&page_lock,flags);
	if(!found){
		if(report.what)page_report_panic(&report);
		EPRET(error?:EBUSY);
	}
	return publish_range(first,request->pages);
}

mm_page_range*mm_page_range_alloc_compact(const mm_page_range_request*request){
	if(!request||request->policy!=MM_PAGE_RANGE_EXACT)EPRET(EINVAL);
	mm_page_range*range=mm_page_range_alloc(request);
	if(range||errno==EINVAL)return range;
	uintn_t first=request->minimum>>PAGE_SIZE_BITS;
	uint64_t deadline=timer_read_milliseconds()+MM_COMPACT_EXACT_WAIT_MS;
	if(!mm_page_compact_range_isolate(first,request->pages,MM_COMPACT_EXACT_WAIT_MS))EPRET(EBUSY);
	return finish_compact_range(request,first,deadline);
}

static bool compact_any_watermark_possible(size_t pages){
	uintn_t flags=spinlock_lock_irqsave(&page_lock);
	bool possible=free_pages_count>=pages&&free_pages_count-pages>=page_watermarks.min;
	spinlock_unlock_irqrestore(&page_lock,flags);
	return possible;
}

static mm_page_range*compact_any_scan(
	const mm_page_range_request*request,int*error_out
){
	uintn_t first=request->minimum>>PAGE_SIZE_BITS;
	if(request->minimum%PAGE_SIZE)first++;
	uintn_t end=(request->maximum>>PAGE_SIZE_BITS)+1;
	if(request->maximum%PAGE_SIZE!=PAGE_SIZE-1)end--;
	first=MAX(first,mem_map_start_pfn);
	end=MIN(end,mem_map_end_pfn);
	if(first>=end||request->pages>end-first){
		*error_out=ENOMEM;
		return NULL;
	}
	if(!aligned_first(first,request->alignment_pages,&first)){
		*error_out=EOVERFLOW;
		return NULL;
	}
	if(first>=end||request->pages>end-first){
		*error_out=ENOMEM;
		return NULL;
	}
	/* Compaction cannot succeed below the same minimum watermark as claiming. */
	if(!compact_any_watermark_possible(request->pages)){
		*error_out=ENOMEM;
		return NULL;
	}
	int last_error=ENOMEM;
	size_t windows=0;
	unsigned attempts=0;
	while(first<end&&request->pages<=end-first&&
		windows<MM_COMPACT_ANY_MAX_WINDOWS&&attempts<MM_COMPACT_ANY_MAX_ATTEMPTS){
		windows++;
		if(!mm_page_compact_range_candidate(first,request->pages)){
			/* This is only the cheap eligibility probe. Advance by the
			 * requested alignment so another candidate in the same window
			 * can still be considered. */
			if(first>UINTN_MAX-request->alignment_pages)break;
			first+=request->alignment_pages;
			continue;
		}
		mm_page_range_request exact=*request;
		exact.minimum=first<<PAGE_SIZE_BITS;
		exact.maximum=((first+request->pages)<<PAGE_SIZE_BITS)-1;
		exact.policy=MM_PAGE_RANGE_EXACT;
		attempts++;
		uint64_t deadline=timer_read_milliseconds()+MM_COMPACT_EXACT_WAIT_MS;
		mm_page_range*range=finish_compact_range(&exact,first,deadline);
		if(range)return range;
		last_error=errno?:EBUSY;
		/* Actual migration failed after this window was isolated. Skip the
		 * whole window before trying again. */
		if(first>UINTN_MAX-request->pages)break;
		first+=request->pages;
		if(!aligned_first(first,request->alignment_pages,&first))break;
	}
	*error_out=last_error;
	return NULL;
}

typedef struct compact_any_job{
	mm_page_range_request request;
	mm_page_range*range;
	int error;
}compact_any_job;

static int compact_any_worker(void*argument){
	compact_any_job*job=argument;
	job->range=compact_any_scan(&job->request,&job->error);
	return 0;
}

mm_page_range*mm_page_range_alloc_compact_any(const mm_page_range_request*request){
	if(!request||request->policy!=MM_PAGE_RANGE_FIRST)EPRET(EINVAL);
	mm_page_range*range=mm_page_range_alloc(request);
	if(range||errno==EINVAL)return range;
	if(!compact_any_watermark_possible(request->pages))EPRET(ENOMEM);
	compact_any_job job={.request=*request,.error=ENOMEM};
	task*worker=task_create_kernel_ex(
		"mm-range-compact",compact_any_worker,&job,TASK_PRIORITY_DEFAULT,false
	);
	if(!worker)EPRET(ENOMEM);
	int error=task_start(worker);
	if(error){
		task_free(worker);
		EPRET(error);
	}
	int code=0;
	error=task_join(worker,&code);
	if(error)EPRET(error);
	if(code)EPRET(code);
	if(job.range)return job.range;
	EPRET(job.error?:ENOMEM);
}

mm_page_range*mm_page_range_ref(mm_page_range*range){
	if(!range)return NULL;
	unsigned refs=__atomic_load_n(&range->refs,__ATOMIC_RELAXED);
	for(;;){
		if(!refs||refs==UINT_MAX)return NULL;
		if(__atomic_compare_exchange_n(&range->refs,&refs,refs+1,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED))return range;
	}
}

void mm_page_range_unref(mm_page_range*range){
	if(!range||__atomic_sub_fetch(&range->refs,1,__ATOMIC_ACQ_REL))return;
	release_range(range->start,range->pages);
	mm_slab_free(range);
}

uintn_t mm_page_range_phys(const mm_page_range*range){
	return range?range->start<<PAGE_SIZE_BITS:0;
}

size_t mm_page_range_pages(const mm_page_range*range){
	return range?range->pages:0;
}

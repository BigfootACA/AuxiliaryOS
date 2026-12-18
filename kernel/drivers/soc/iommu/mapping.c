/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Per-device IOMMU mapping operations.
 */

#include"iommu-core.h"
#include<kernel/mm/page.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>

static int iommu_map_rejected(device*dev,uint64_t iova,uint64_t paddr,size_t size,
	unsigned prot,const char*reason,int error){
	static unsigned reports;
	int saved=errno;
	if(__atomic_fetch_add(&reports,1U,__ATOMIC_RELAXED)<16U)
		log_debug("IOMMU map rejected: %s device %s IOVA %#llx PA %#llx size %zu prot %#x errno %d",
			reason,dev?dev->id:"none",(unsigned long long)iova,
			(unsigned long long)paddr,size,prot,error);
	errno=saved;
	return error;
}

static bool mapping_valid(iommu_domain*domain,uint64_t iova,size_t size){
	uint64_t last;
	if(!size||iova>UINT64_MAX-(size-1))return false;
	last=iova+(size-1);
	return iova>=domain->aperture_start&&last<=domain->aperture_end;
}

static int iommu_find_iova(
	iommu_domain*domain,iommu_domain_pin*pin,
	uint64_t minimum,uint64_t limit,size_t size,uint64_t align,uint64_t*iova
){
	uint64_t(*iova_to_phys)(iommu_domain*,uint64_t);
	uint64_t start,end,at,next,scanned=0;
	int r;

	if(!domain||!iova||!size||size%PAGE_SIZE||!align||align<PAGE_SIZE||(align&(align-1U)))
		return EINVAL;
	if(domain->dma_direct||!domain->provider||!domain->provider->ops||
		!(iova_to_phys=domain->provider->ops->iova_to_phys))return ENOTSUP;
	start=MAX(MAX(minimum,(uint64_t)PAGE_SIZE),domain->aperture_start);
	end=MIN(limit,domain->aperture_end);
	if(start>UINT64_MAX-(align-1U)){r=ENOSPC;goto out;}
	start=round_up(start,align);
retry:
	if(start>end||size-1>end-start){r=ENOSPC;goto out;}
	if(pin)r=iommu_reserved_iova_next_pinned(domain,pin,start,size,&next);
	else r=iommu_reserved_iova_next(domain,start,size,&next);
	if(r)goto out;
	if(next!=start){
		if(next>UINT64_MAX-(align-1U)){r=ENOSPC;goto out;}
		start=round_up(next,align);
		goto retry;
	}
	if(domain->provider->ops->unmapped_span){
		size_t span=domain->provider->ops->unmapped_span(domain,start,size);
		if(span>=size){
			*iova=start;
			r=0;
			goto out;
		}
		at=start+span;
		do{
			if(at>=end||at>UINT64_MAX-PAGE_SIZE){r=ENOSPC;goto out;}
			at+=PAGE_SIZE;
			if(!(++scanned&63U))task_yield_if_safe();
		}while(iova_to_phys(domain,at)!=UINT64_MAX);
		if(at>UINT64_MAX-(align-1U)){r=ENOSPC;goto out;}
		start=round_up(at,align);
		goto retry;
	}
	for(at=start;at-start<size;at+=PAGE_SIZE){
		if(!(++scanned&63U))task_yield_if_safe();
		if(iova_to_phys(domain,at)==UINT64_MAX)continue;
		/* Skip the whole mapped run: every retry parses the reserved regions again. */
		do{
			if(at>=end||at>UINT64_MAX-PAGE_SIZE){r=ENOSPC;goto out;}
			at+=PAGE_SIZE;
			if(!(++scanned&63U))task_yield_if_safe();
		}while(iova_to_phys(domain,at)!=UINT64_MAX);
		if(at>UINT64_MAX-(align-1U)){r=ENOSPC;goto out;}
		start=round_up(at,align);
		goto retry;
	}
	*iova=start;
	r=0;
out:
	return r;
}

int iommu_find_iova_domain(
	iommu_domain*domain,uint64_t minimum,uint64_t limit,size_t size,uint64_t*iova
){
	return iommu_find_iova(domain,NULL,minimum,limit,size,PAGE_SIZE,iova);
}

int iommu_find_iova_domain_aligned(
	iommu_domain*domain,uint64_t minimum,uint64_t limit,size_t size,uint64_t align,uint64_t*iova
){
	return iommu_find_iova(domain,NULL,minimum,limit,size,align,iova);
}

int iommu_find_iova_pinned(
	const iommu_domain*domain,iommu_domain_pin*pin,
	uint64_t minimum,uint64_t limit,size_t size,uint64_t*iova
){
	if(!domain||!pin)return EINVAL;
	return iommu_find_iova((iommu_domain*)domain,pin,minimum,limit,size,PAGE_SIZE,iova);
}

int iommu_find_iova_aligned_device(
	device*consumer,uint64_t minimum,uint64_t limit,size_t size,uint64_t align,uint64_t*iova
){
	iommu_attachment**items;
	size_t count;
	int r;

	if(!consumer||!iova||!size||size%PAGE_SIZE||!align||align<PAGE_SIZE||(align&(align-1U)))
		return EINVAL;
	if((r=iommu_attachment_snapshot_get(consumer,&items,&count)))return r;
	if(count!=1)r=ENOTSUP;
	else r=iommu_find_iova_domain_aligned(items[0]->domain,minimum,limit,size,align,iova);
	iommu_attachment_snapshot_put(items,count);
	return r;
}

int iommu_find_iova_device(
	device*consumer,uint64_t minimum,uint64_t limit,size_t size,uint64_t*iova
){
	return iommu_find_iova_aligned_device(consumer,minimum,limit,size,PAGE_SIZE,iova);
}

int iommu_reserve_iova_device(device*consumer,uint64_t start,size_t size){
	iommu_attachment**items;
	iommu_domain*domain;
	size_t count;
	uint64_t end;
	int error;
	if(!consumer||!size||(start|size)%PAGE_SIZE||start>UINT64_MAX-(size-1U))return EINVAL;
	end=start+size-1U;
	if((error=iommu_attachment_snapshot_get(consumer,&items,&count)))return error;
	if(count!=1U){error=ENOTSUP;goto out;}
	domain=items[0]->domain;
	if(domain->dma_direct||!domain->provider->ops->iova_to_phys){error=ENOTSUP;goto out;}
	if(start<domain->aperture_start||end>domain->aperture_end){error=ERANGE;goto out;}
	error=iommu_attachment_reserve_iova(items[0],start,end);
out:
	iommu_attachment_snapshot_put(items,count);
	return error;
}

int iommu_unreserve_iova_device(device*consumer,uint64_t start,size_t size){
	iommu_attachment**items;
	size_t count;
	int error;
	if(!consumer||!size||(start|size)%PAGE_SIZE||start>UINT64_MAX-(size-1U))return EINVAL;
	if((error=iommu_attachment_snapshot_get(consumer,&items,&count)))return error;
	if(count!=1U)error=ENOTSUP;
	else error=iommu_attachment_unreserve_iova(items[0],start,start+size-1U);
	iommu_attachment_snapshot_put(items,count);
	return error;
}

int iommu_map_sg_device(
	device*consumer,uint64_t iova,const struct dma_sg*sg,unsigned count,
	unsigned prot,size_t*mapped,iommu_map_stats*stats
){
	iommu_attachment**items;
	iommu_iova_claim claim;
	size_t n,total=0;
	uint64_t start=stats?timer_read_tick():0,end,begin=start,frequency=stats?timer_read_freq():0;
	int r;

	if(stats)*stats=(iommu_map_stats){0};
	if(!mapped)return EINVAL;
	*mapped=0;
	if(!consumer||!sg||!count||iova%PAGE_SIZE||!(prot&(IOMMU_READ|IOMMU_WRITE)))return EINVAL;
	for(unsigned i=0;i<count;i++){
		if(!sg[i].len||sg[i].len%PAGE_SIZE||sg[i].addr%PAGE_SIZE||
			sg[i].addr>UINT64_MAX-(sg[i].len-1)||sg[i].len>SIZE_MAX-total)return EINVAL;
		total+=sg[i].len;
	}
	end=stats?timer_read_tick():0;
	if(stats&&frequency)stats->validate_us=(end-start)*1000000/frequency;
	start=end;
	r=iommu_attachment_snapshot_get(consumer,&items,&n);
	end=stats?timer_read_tick():0;
	if(stats&&frequency)stats->snapshot_us=(end-start)*1000000/frequency;
	if(r)return r;
	begin=end;
	if(n!=1||items[0]->domain->dma_direct){r=ENOTSUP;goto out;}
	if(!mapping_valid(items[0]->domain,iova,total)){r=ERANGE;goto out;}
	if((r=iommu_mapping_claim(items[0]->domain,consumer,iova,total,true,&claim)))goto out;
	start=stats?timer_read_tick():0;
	if(stats&&frequency)stats->validate_us+=(start-begin)*1000000/frequency;
	for(unsigned i=0;i<count;i++){
		r=iommu_owned_map(items[0],iova+*mapped,sg[i].addr,sg[i].len,prot);
		if(r)break;
		*mapped+=sg[i].len;
	}
	end=stats?timer_read_tick():0;
	if(stats&&frequency)stats->map_us=(end-start)*1000000/frequency;
	if(*mapped&&items[0]->provider->ops->flush_all)
		items[0]->provider->ops->flush_all(items[0]->domain);
	iommu_mapping_release(&claim);
	if(stats&&frequency)stats->flush_us=(timer_read_tick()-end)*1000000/frequency;
out:
	start=stats?timer_read_tick():0;
	iommu_attachment_snapshot_put(items,n);
	if(stats&&frequency)stats->release_us=(timer_read_tick()-start)*1000000/frequency;
	return r;
}

static int iommu_map_domain(iommu_attachment*attachment,device*consumer,
	uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	iommu_iova_claim claim;
	iommu_domain*domain=attachment?attachment->domain:NULL;
	iommu_provider*provider=attachment?attachment->provider:NULL;
	const char*reason="provider";
	int r;
	if(unlikely(!consumer||!domain||!provider||!provider->ops||
		!provider->ops->map||!size||!(prot&(IOMMU_READ|IOMMU_WRITE))))
		return iommu_map_rejected(consumer,iova,paddr,size,prot,"arguments",EINVAL);
	if(!mapping_valid(domain,iova,size)){
		reason="aperture";
		r=ERANGE;
		goto out;
	}
	if((r=iommu_mapping_claim(domain,consumer,iova,size,true,&claim)))goto out;
	/* Streaming aliases retire at page granularity. */
	r=iommu_owned_map(attachment,iova,paddr,size,prot);
	iommu_mapping_release(&claim);
	if(!r&&provider->ops->flush_all)provider->ops->flush_all(domain);
out:
	return r?iommu_map_rejected(consumer,iova,paddr,size,prot,reason,r):0;
}

int iommu_map_device(device*consumer,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	iommu_attachment**attachments;
	size_t count=0;
	int r;
	if(unlikely(!consumer||!size||!(prot&(IOMMU_READ|IOMMU_WRITE))))
		return iommu_map_rejected(consumer,iova,paddr,size,prot,"arguments",EINVAL);
	if((r=iommu_attachment_snapshot_get(consumer,&attachments,&count))!=0)
		return iommu_map_rejected(consumer,iova,paddr,size,prot,"attachments",r);
	if(!count){
		iommu_attachment_snapshot_put(attachments,count);
		return iommu_map_rejected(consumer,iova,paddr,size,prot,"no attachment",ENODEV);
	}
	/* Partial rollback across providers needs a separate transaction ledger. */
	if(count>1)r=iommu_map_rejected(consumer,iova,paddr,size,prot,
		"multiple attachments",ENOTSUP);
	else r=iommu_map_domain(attachments[0],consumer,iova,paddr,size,prot);
	iommu_attachment_snapshot_put(attachments,count);
	return r;
}

int iommu_map_pinned_device(
	device*consumer,const iommu_domain*domain,iommu_domain_pin*pin,
	uint64_t iova,uint64_t paddr,
	size_t size,unsigned prot
){
	iommu_attachment*attachment=pin?pin->attachment:NULL;
	int r;
	if(unlikely(!consumer||!domain||!attachment||attachment->consumer!=consumer||
		attachment->domain!=domain||!size||!(prot&(IOMMU_READ|IOMMU_WRITE))))
		return iommu_map_rejected(consumer,iova,paddr,size,prot,"arguments",EINVAL);
	r=iommu_map_domain(attachment,consumer,iova,paddr,size,prot);
	return r?iommu_map_rejected(consumer,iova,paddr,size,prot,"pinned provider",r):0;
}

int iommu_remap_device(
	device*consumer,uint64_t iova,uint64_t paddr,size_t size,
	unsigned old_prot,unsigned new_prot
){
	const iommu_domain*domain;
	iommu_domain_pin*pin;
	int r;
	if(unlikely(!consumer||!size||!(old_prot&(IOMMU_READ|IOMMU_WRITE))||
		!(new_prot&(IOMMU_READ|IOMMU_WRITE))))
		return iommu_map_rejected(consumer,iova,paddr,size,new_prot,
			"remap arguments",EINVAL);
	if((r=iommu_device_domain_pin(consumer,&domain,&pin))!=0)
		return iommu_map_rejected(consumer,iova,paddr,size,new_prot,
			"remap attachment",r);
	if(!mapping_valid((iommu_domain*)domain,iova,size)){
		iommu_domain_pin_put(pin);
		return iommu_map_rejected(consumer,iova,paddr,size,new_prot,
			"remap aperture",ERANGE);
	}
	if(!domain->provider->ops->remap){
		iommu_domain_pin_put(pin);
		return iommu_map_rejected(consumer,iova,paddr,size,new_prot,
			"remap provider",ENOTSUP);
	}
	r=iommu_mapping_guard_lock(pin);
	if(!r){
		r=iommu_remap_guarded(pin,iova,paddr,size,old_prot,new_prot);
		iommu_mapping_guard_unlock(pin);
	}
	iommu_domain_pin_put(pin);
	if(r)return iommu_map_rejected(consumer,iova,paddr,size,new_prot,
		"remap provider",r);
	return 0;
}

size_t iommu_unmap_device(device*consumer,uint64_t iova,size_t size){
	iommu_attachment**attachments;
	size_t count=0;
	size_t unmapped=size,done;
	if(unlikely(!consumer||!size))return 0;
	if(iommu_attachment_snapshot_get(consumer,&attachments,&count)!=0)return 0;
	if (count > 1) {
		iommu_attachment_snapshot_put(attachments, count);
		return 0;
	}
	if(count){
		iommu_attachment*attachment=attachments[0];
		done=iommu_owned_unmap(attachment,iova,size,true);
		if(done<unmapped)unmapped=done;
		if(done&&attachment->provider->ops->flush_all)
			attachment->provider->ops->flush_all(attachment->domain);
	}
	iommu_attachment_snapshot_put(attachments,count);
	return count?unmapped:0;
}

size_t iommu_unmap_pinned_device(device*consumer,const iommu_domain*domain,
	iommu_domain_pin*pin,uint64_t iova,size_t size){
	iommu_attachment*attachment=pin?pin->attachment:NULL;
	size_t done;
	if(!consumer||!domain||!attachment||attachment->consumer!=consumer||
		attachment->domain!=domain||!size)return 0;
	done=iommu_owned_unmap(attachment,iova,size,false);
	if(done&&attachment->provider->ops->flush_all)
		attachment->provider->ops->flush_all(attachment->domain);
	return done;
}

uint64_t iommu_iova_to_phys_device(device*consumer,uint64_t iova){
	iommu_attachment**attachments;
	size_t count=0;
	uint64_t phys=UINT64_MAX;
	if(unlikely(!consumer))return UINT64_MAX;
	if(iommu_attachment_snapshot_get(consumer,&attachments,&count)!=0)return UINT64_MAX;
	if(count){
		iommu_attachment*attachment=attachments[0];
		if(attachment->provider->ops->iova_to_phys){
			phys=attachment->provider->ops->iova_to_phys(
				attachment->domain,
				iova
			);
		}
	}
	iommu_attachment_snapshot_put(attachments,count);
	return phys;
}

int iommu_mapping_matches_device(device*consumer,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	iommu_attachment**attachments;
	iommu_attachment*attachment;
	size_t count=0;
	int error;
	if(!consumer||!size||(iova|paddr|size)%PAGE_SIZE||!(prot&(IOMMU_READ|IOMMU_WRITE)))return EINVAL;
	if(iova>UINT64_MAX-(size-1U)||paddr>UINT64_MAX-(size-1U))return ERANGE;
	if((error=iommu_attachment_snapshot_get(consumer,&attachments,&count)))return error;
	if(count!=1U){
		iommu_attachment_snapshot_put(attachments,count);
		return ENOTSUP;
	}
	attachment=attachments[0];
	if(!mapping_valid(attachment->domain,iova,size))error=ERANGE;
	else if(attachment->domain->dma_direct||!attachment->provider->ops->mapping_matches)error=ENOTSUP;
	else error=attachment->provider->ops->mapping_matches(attachment->domain,iova,paddr,size,prot);
	iommu_attachment_snapshot_put(attachments,count);
	return error;
}

int iommu_device_context_bank(device*consumer,unsigned*bank){
	iommu_attachment**attachments;
	size_t count=0;
	int error;
	if(!consumer||!bank)return EINVAL;
	if((error=iommu_attachment_snapshot_get(consumer,&attachments,&count))!=0)return error;
	if(count!=1U)error=count?ENOTSUP:ENODEV;
	else if(!attachments[0]->provider->ops->context_bank)error=ENOTSUP;
	else error=attachments[0]->provider->ops->context_bank(attachments[0]->domain,bank);
	iommu_attachment_snapshot_put(attachments,count);
	return error;
}

int iommu_report_faults(device*consumer){
	iommu_attachment**attachments;
	size_t count=0;
	int error;
	if(!consumer)return EINVAL;
	if((error=iommu_attachment_snapshot_get(consumer,&attachments,&count))!=0)return error;
	if(count!=1U)error=count?ENOTSUP:ENODEV;
	else if(!attachments[0]->provider->ops->report_faults)error=ENOTSUP;
	else error=attachments[0]->provider->ops->report_faults(attachments[0]->domain);
	iommu_attachment_snapshot_put(attachments,count);
	return error;
}

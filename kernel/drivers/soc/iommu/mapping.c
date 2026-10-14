/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Per-device IOMMU mapping operations.
 */

#include"iommu-core.h"

static bool mapping_valid(iommu_domain*domain,uint64_t iova,size_t size){
	uint64_t last;
	if(!size||iova>UINT64_MAX-(size-1))return false;
	last=iova+(size-1);
	return iova>=domain->aperture_start&&last<=domain->aperture_end;
}

int iommu_map_device(device*consumer,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	iommu_attachment**attachments;
	size_t count=0,mapped=0;
	int r=ENODEV;
	if(unlikely(!consumer||!size||!(prot&(IOMMU_READ|IOMMU_WRITE))))return EINVAL;
	if((r=iommu_attachment_snapshot_get(consumer,&attachments,&count))!=0)return r;
	if(!count){
		iommu_attachment_snapshot_put(attachments,count);
		return ENODEV;
	}
	/* Partial rollback across providers needs a separate transaction ledger. */
	if (count > 1) {
		iommu_attachment_snapshot_put(attachments, count);
		return ENOTSUP;
	}
	for(size_t i=0;i<count;i++){
		iommu_attachment*attachment=attachments[i];
		if(!mapping_valid(attachment->domain,iova,size)){
			r=ERANGE;
			goto rollback;
		}
		r=attachment->provider->ops->map(
			attachment->domain,
			iova,
			paddr,
			size,
			prot
		);
		if(r)goto rollback;
		if(attachment->provider->ops->flush_all)
			attachment->provider->ops->flush_all(attachment->domain);
		mapped++;
		r=0;
	}
	iommu_attachment_snapshot_put(attachments,count);
	return r;
rollback:
	for(size_t i=0;i<mapped;i++){
		iommu_attachment*attachment=attachments[i];
		(void)attachment->provider->ops->unmap(attachment->domain,iova,size);
		if(attachment->provider->ops->flush_all)
			attachment->provider->ops->flush_all(attachment->domain);
	}
	iommu_attachment_snapshot_put(attachments,count);
	return r;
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
	for(size_t i=0;i<count;i++){
		iommu_attachment*attachment=attachments[i];
		done=attachment->provider->ops->unmap(
			attachment->domain,
			iova,
			size
		);
		if(done<unmapped)unmapped=done;
		if(attachment->provider->ops->flush_all)
			attachment->provider->ops->flush_all(attachment->domain);
	}
	iommu_attachment_snapshot_put(attachments,count);
	return count?unmapped:0;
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

// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dma-stream"
#include "dma-private.h"
#include<kernel/mm/page.h>

typedef struct dma_stream_mapping{
	device*dev;
	void*cpu;
	dma_addr_t address;
	uint64_t iova;
	size_t size,span,mapped,unmapped;
	dma_direction direction;
	dma_iommu_batch*reservation;
	unsigned active;
	bool busy,retiring,synced;
	struct dma_stream_mapping*next;
}dma_stream_mapping;

static spinlock stream_lock=spinlock_initiator;
static dma_stream_mapping*streams;

bool dma_stream_has_mappings(device*dev){
	bool found=false;
	uintn_t flags=spinlock_lock_irqsave(&stream_lock);
	for(dma_stream_mapping*m=streams;m;m=m->next)
		if(m->dev==dev){found=true;break;}
	spinlock_unlock_irqrestore(&stream_lock,flags);
	return found;
}

int dma_stream_check_coverage(bool(*covered)(device*,void*),void*context){
	device*owners[8];
	unsigned count=0;
	int r=0;
	uintn_t flags=spinlock_lock_irqsave(&stream_lock);
	for(dma_stream_mapping*m=streams;m;m=m->next)
		if(m->dev&&!m->reservation&&!covered(m->dev,context)){
			if(count<ARRAY_SIZE(owners))owners[count++]=m->dev;
			r=ENOTSUP;
		}
	spinlock_unlock_irqrestore(&stream_lock,flags);
	for(unsigned i=0;i<count;i++)
		log_warn("DMA owner %s has an in-flight streaming allocation",owners[i]->id);
	return r;
}

static int stream_retire(dma_stream_mapping*m){
	dma_stream_mapping**at;
	size_t remaining,done;
	int r=0;
	uintn_t flags;
	while(m->unmapped<m->mapped){
		remaining=m->mapped-m->unmapped;
		done=iommu_unmap_device(m->dev,m->iova+m->unmapped,remaining);
		if(done>remaining||done%PAGE_SIZE)r=EIO;
		else if(!done)r=EIO;
		if(r)break;
		m->unmapped+=done;
	}
	if(r){
		flags=spinlock_lock_irqsave(&stream_lock);
		m->retiring=true;
		m->busy=false;
		spinlock_unlock_irqrestore(&stream_lock,flags);
		return r;
	}
	/* iommu_unmap_device completes its TLB invalidation before releasing space. */
	if(m->synced)dma_for_cpu(m->dev,m->cpu,m->size,m->direction);
	dma_iommu_unreserve(m->reservation);
	flags=spinlock_lock_irqsave(&stream_lock);
	for(at=&streams;*at&&*at!=m;at=&(*at)->next);
	assert(*at==m);
	*at=m->next;
	spinlock_unlock_irqrestore(&stream_lock,flags);
	free(m);
	return 0;
}

dma_addr_t dma_stream_map(device*dev,void*cpu,uint64_t physical,size_t size,dma_direction direction){
	dma_stream_mapping*m;
	dma_sg*sg;
	dma_iommu_batch*reservation;
	uint64_t iova;
	size_t offset=physical&(PAGE_SIZE-1U),span,count;
	unsigned prot=IOMMU_NOEXEC|IOMMU_PAGE_ONLY;
	int r;
	uintn_t flags;
	if(size>SIZE_MAX-offset||size+offset>SIZE_MAX-(PAGE_SIZE-1U)){
		SETERR(EOVERFLOW);
		return UINT64_MAX;
	}
	span=round_up(size+offset,PAGE_SIZE);
	count=span/PAGE_SIZE;
	if(count>UINT_MAX||count>SIZE_MAX/sizeof(*sg)){
		SETERR(EOVERFLOW);
		return UINT64_MAX;
	}
	m=zalloc(sizeof(*m));
	sg=zalloc(count*sizeof(*sg));
	if(!m||!sg){free(m);free(sg);SETERR(ENOMEM);return UINT64_MAX;}
	m->dev=dev,m->cpu=cpu,m->size=size,m->span=span,m->direction=direction,m->busy=true;
	m->iova=UINT64_MAX;
	flags=spinlock_lock_irqsave(&stream_lock);
	if(dev&&__atomic_load_n(&dev->dma_stopped,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&stream_lock,flags);
		free(m);free(sg);SETERR(ESHUTDOWN);
		return UINT64_MAX;
	}
	m->next=streams,streams=m;
	spinlock_unlock_irqrestore(&stream_lock,flags);
	r=dma_iommu_reserve(dev,dev&&dev->dma_mask?dev->dma_mask:UINT64_MAX,
		span,PAGE_SIZE,0,PAGE_SIZE,&reservation,&iova);
	if(r)goto fail;
	flags=spinlock_lock_irqsave(&stream_lock);
	m->reservation=reservation,m->iova=iova,m->address=iova+offset;
	spinlock_unlock_irqrestore(&stream_lock,flags);
	for(size_t i=0;i<count;i++)
		sg[i]=(dma_sg){.addr=physical-offset+i*PAGE_SIZE,.len=PAGE_SIZE};
	if(direction!=DMA_FROM_DEVICE)prot|=IOMMU_READ;
	if(direction!=DMA_TO_DEVICE)prot|=IOMMU_WRITE;
	if(dma_is_coherent(dev))prot|=IOMMU_CACHE;
	dma_for_device(dev,cpu,size,direction);
	m->synced=true;
	r=iommu_map_sg_device(dev,m->iova,sg,(unsigned)count,prot,&m->mapped,NULL);
	if(r)goto fail;
	flags=spinlock_lock_irqsave(&stream_lock);
	if(dev&&__atomic_load_n(&dev->dma_stopped,__ATOMIC_ACQUIRE))r=ESHUTDOWN;
	else m->busy=false;
	spinlock_unlock_irqrestore(&stream_lock,flags);
	if(r)goto fail;
	free(sg);
	return iova+offset;
fail:
	free(sg);
	if(stream_retire(m))log_warn("streaming map rollback retained for %s",dev?dev->id:"unknown");
	SETERR(r);
	return UINT64_MAX;
}

bool dma_stream_unmap(device*dev,dma_addr_t address,size_t size,dma_direction direction){
	dma_stream_mapping*m;
	bool owned=false;
	uintn_t flags=spinlock_lock_irqsave(&stream_lock);
	for(m=streams;m;m=m->next){
		if(m->dev!=dev||address<m->iova||address-m->iova>=m->span)continue;
		owned=true;
		if(m->address==address&&m->size==size&&m->direction==direction)break;
	}
	if(m&&(m->busy||m->active))m=NULL;
	if(m)m->busy=m->retiring=true;
	spinlock_unlock_irqrestore(&stream_lock,flags);
	if(m&&stream_retire(m))log_warn("streaming unmap retained for %s",dev?dev->id:"unknown");
	return owned;
}

bool dma_stream_sync(device*dev,dma_addr_t address,size_t size,dma_direction direction,bool for_cpu){
	dma_stream_mapping*m;
	void*cpu=NULL;
	bool owned=false;
	uintn_t flags=spinlock_lock_irqsave(&stream_lock);
	for(m=streams;m;m=m->next){
		if(m->dev!=dev||address<m->iova||address-m->iova>=m->span)continue;
		owned=true;
		if(m->busy||m->retiring||m->direction!=direction||!size||
			address<m->address||address-m->address>=m->size||
			size>m->size-(address-m->address)||m->active==UINT_MAX)break;
		m->active++;
		cpu=(uint8_t*)m->cpu+(address-m->address);
		break;
	}
	spinlock_unlock_irqrestore(&stream_lock,flags);
	if(cpu){
		if(for_cpu)dma_for_cpu(dev,cpu,size,direction);
		else dma_for_device(dev,cpu,size,direction);
		flags=spinlock_lock_irqsave(&stream_lock);
		m->active--;
		spinlock_unlock_irqrestore(&stream_lock,flags);
	}
	return owned;
}

int dma_stream_shutdown(device*dev){
	for(;;){
		dma_stream_mapping*m;
		uintn_t flags=spinlock_lock_irqsave(&stream_lock);
		for(m=streams;m&&m->dev!=dev;m=m->next);
		if(m&&(m->busy||m->active)){
			spinlock_unlock_irqrestore(&stream_lock,flags);
			return EBUSY;
		}
		if(m)m->busy=m->retiring=true;
		spinlock_unlock_irqrestore(&stream_lock,flags);
		if(!m)return 0;
		int r=stream_retire(m);
		if(r)return r;
	}
}

dma_addr_t dma_map_page(device*dev,struct page*page,size_t offset,size_t size,dma_direction dir){
	if(!page||offset>=PAGE_SIZE){SETERR(EINVAL);return UINT64_MAX;}
	return dma_map_single(dev,(uint8_t*)page_to_virt(page)+offset,size,dir);
}

void dma_unmap_page(device*dev,dma_addr_t address,size_t size,dma_direction dir){
	dma_unmap_single(dev,address,size,dir);
}

unsigned dma_map_sg(device*dev,dma_sg*sg,unsigned count,dma_direction dir){
	if(!sg||!count||(unsigned)dir>DMA_BIDIRECTIONAL){SETERR(EINVAL);return 0;}
	for(unsigned i=0;i<count;i++){
		sg[i].mapped=false;
		sg[i].addr=UINT64_MAX;
	}
	for(unsigned i=0;i<count;i++)
		if(!sg[i].cpu||!sg[i].len){SETERR(EINVAL);return 0;}
	for(unsigned i=0;i<count;i++){
		sg[i].addr=dma_map_single(dev,sg[i].cpu,sg[i].len,dir);
		if(sg[i].addr==UINT64_MAX){
			int r=errno;
			while(i){
				i--;
				if(sg[i].mapped){
					dma_unmap_single(dev,sg[i].addr,sg[i].len,dir);
					sg[i].mapped=false;
					sg[i].addr=UINT64_MAX;
				}
			}
			SETERR(r);
			return 0;
		}
		sg[i].mapped=true;
	}
	return count;
}

void dma_unmap_sg(device*dev,dma_sg*sg,unsigned count,dma_direction dir){
	if(!sg)return;
	for(unsigned i=0;i<count;i++){
		if(!sg[i].mapped)continue;
		sg[i].mapped=false;
		dma_unmap_single(dev,sg[i].addr,sg[i].len,dir);
		sg[i].addr=UINT64_MAX;
	}
}

void dma_sync_sg_for_cpu(device*dev,dma_sg*sg,unsigned count,dma_direction dir){
	if(!sg)return;
	for(unsigned i=0;i<count;i++)
		if(sg[i].mapped)dma_sync_single_for_cpu(dev,sg[i].addr,sg[i].len,dir);
}

void dma_sync_sg_for_device(device*dev,dma_sg*sg,unsigned count,dma_direction dir){
	if(!sg)return;
	for(unsigned i=0;i<count;i++)
		if(sg[i].mapped)dma_sync_single_for_device(dev,sg[i].addr,sg[i].len,dir);
}

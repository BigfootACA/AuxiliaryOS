// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dma-stream"
#include "dma-private.h"
#include<avltree.h>
#include<kernel/mm/page.h>

typedef struct dma_stream_mapping{
	avl_node node;
	device*dev;
	void*cpu;
	dma_addr_t address;
	uint64_t iova;
	size_t size,span,mapped,unmapped;
	dma_direction direction;
	dma_iommu_batch*reservation;
	/* The bounce page of a mapping that would not go away. */
	dma_bounce*bounce;
	unsigned active;
	bool busy,retiring,synced;
}dma_stream_mapping;

/* No page is at these. They put a mapping behind all the others of its device:
 * one that gave its address back, and last of all one that has none yet. */
#define STREAM_GONE    (UINT64_MAX-1U)
#define STREAM_PENDING UINT64_MAX

/* In order of device and address. */
static avl_root streams;
static spinlock stream_lock=spinlock_initiator;

static dma_stream_mapping*stream_entry(avl_node*node){
	return node?container_of(node,dma_stream_mapping,node):NULL;
}

static bool stream_before(const dma_stream_mapping*a,const dma_stream_mapping*b){
	if(a->dev!=b->dev)return (uintptr_t)a->dev<(uintptr_t)b->dev;
	if(a->iova!=b->iova)return a->iova<b->iova;
	return (uintptr_t)a<(uintptr_t)b;
}

static void stream_link(dma_stream_mapping*m){
	avl_node**link=&streams.node,*parent=NULL;
	while(*link){
		dma_count_step();
		parent=*link;
		link=stream_before(m,stream_entry(parent))?&parent->left:&parent->right;
	}
	avl_insert(&streams,&m->node,parent,link);
}

/* The first mapping of the lowest device at or above dev. */
static dma_stream_mapping*stream_first(device*dev){
	dma_stream_mapping*found=NULL;
	for(avl_node*node=streams.node;node;){
		dma_stream_mapping*m=stream_entry(node);
		dma_count_step();
		if((uintptr_t)m->dev>=(uintptr_t)dev)found=m,node=node->left;
		else node=node->right;
	}
	return found;
}

/* The last mapping of dev that starts at or below address. */
static dma_stream_mapping*stream_last(device*dev,uint64_t address){
	dma_stream_mapping*found=NULL;
	for(avl_node*node=streams.node;node;){
		dma_stream_mapping*m=stream_entry(node);
		dma_count_step();
		if(m->dev==dev?m->iova<=address:(uintptr_t)m->dev<(uintptr_t)dev)
			found=m,node=node->right;
		else node=node->left;
	}
	return found&&found->dev==dev?found:NULL;
}

static dma_stream_mapping*stream_find(device*dev,dma_addr_t address){
	dma_stream_mapping*m=stream_last(dev,address);
	return m&&address-m->iova<m->span?m:NULL;
}

bool dma_stream_has_mappings(device*dev){
	uintn_t flags=spinlock_lock_irqsave(&stream_lock);
	dma_stream_mapping*m=stream_first(dev);
	bool found=m&&m->dev==dev;
	spinlock_unlock_irqrestore(&stream_lock,flags);
	return found;
}

int dma_stream_check_coverage(bool(*covered)(device*,void*),void*context){
	device*owners[8];
	unsigned count=0;
	int r=0;
	uintn_t flags=spinlock_lock_irqsave(&stream_lock);
	for(dma_stream_mapping*m=stream_first(NULL);m;
		m=stream_first((device*)((uintptr_t)m->dev+1U))){
		if(!m->dev||stream_last(m->dev,STREAM_PENDING)->iova!=STREAM_PENDING||
			covered(m->dev,context))continue;
		if(count<ARRAY_SIZE(owners))owners[count++]=m->dev;
		r=ENOTSUP;
	}
	spinlock_unlock_irqrestore(&stream_lock,flags);
	for(unsigned i=0;i<count;i++)
		log_warn("DMA owner %s has an in-flight streaming allocation",owners[i]->id);
	return r;
}

#ifdef CONFIG_SELFTEST
unsigned int dma_stream_test_syncs;
#endif

/* Once: the owner writes to its buffer after this. */
static void stream_sync_for_owner(dma_stream_mapping*m){
	if(!m->synced)return;
	dma_for_cpu(m->dev,m->cpu,m->size,m->direction);
	m->synced=false;
#ifdef CONFIG_SELFTEST
	if(m->dev==dma_test_watched)
		__atomic_add_fetch(&dma_stream_test_syncs,1,__ATOMIC_RELAXED);
#endif
}

/* The bounce page, if one is passed in, goes back or stays with the mapping. */
static int stream_retire(dma_stream_mapping*m,dma_bounce*bounce){
	static bool warned;
	dma_iommu_batch*reservation;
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
		/* The buffer goes back to its owner although the device may still
		 * reach it. Only a page of this layer's own can be held back. */
		stream_sync_for_owner(m);
		if(bounce)dma_bounce_copy_back(bounce,m->direction);
		if(!__atomic_exchange_n(&warned,true,__ATOMIC_RELAXED))
			log_warn("streaming mapping of %s retained: the device may still reach it",
				m->dev?m->dev->id:"unknown");
		flags=spinlock_lock_irqsave(&stream_lock);
		if(bounce)m->bounce=bounce;
		m->retiring=true;
		m->busy=false;
		spinlock_unlock_irqrestore(&stream_lock,flags);
		return r;
	}
	/* iommu_unmap_device completes its TLB invalidation before releasing space. */
	stream_sync_for_owner(m);
	if(bounce)dma_bounce_finish(bounce,m->direction);
	/* The address may be given out again at once: do not be found there. */
	flags=spinlock_lock_irqsave(&stream_lock);
	reservation=m->reservation;
	avl_erase(&streams,&m->node);
	m->reservation=NULL,m->iova=STREAM_GONE;
	stream_link(m);
	spinlock_unlock_irqrestore(&stream_lock,flags);
	dma_iommu_unreserve(reservation);
	flags=spinlock_lock_irqsave(&stream_lock);
	avl_erase(&streams,&m->node);
	bounce=m->bounce;
	spinlock_unlock_irqrestore(&stream_lock,flags);
	/* Its data went back when the mapping was first retained. */
	if(bounce)dma_bounce_free(bounce);
	free(m);
	return 0;
}

dma_addr_t dma_stream_map(device*dev,void*cpu,uint64_t physical,size_t size,
	dma_direction direction,dma_bounce**bounce){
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
	m->iova=STREAM_PENDING;
	flags=spinlock_lock_irqsave(&stream_lock);
	if(dev&&__atomic_load_n(&dev->dma_stopped,__ATOMIC_ACQUIRE)){
		spinlock_unlock_irqrestore(&stream_lock,flags);
		free(m);free(sg);SETERR(ESHUTDOWN);
		return UINT64_MAX;
	}
	stream_link(m);
	spinlock_unlock_irqrestore(&stream_lock,flags);
	r=dma_iommu_reserve(dev,dev&&dev->dma_mask?dev->dma_mask:UINT64_MAX,
		span,PAGE_SIZE,0,PAGE_SIZE,&reservation,&iova);
	if(r)goto fail;
	flags=spinlock_lock_irqsave(&stream_lock);
	avl_erase(&streams,&m->node);
	m->reservation=reservation,m->iova=iova,m->address=iova+offset;
	stream_link(m);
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
	(void)stream_retire(m,bounce?*bounce:NULL);
	if(bounce)*bounce=NULL;
	SETERR(r);
	return UINT64_MAX;
}

dma_unmap_state dma_stream_unmap(device*dev,dma_addr_t address,size_t size,
	dma_direction direction,dma_bounce*bounce){
	dma_stream_mapping*m;
	uintn_t flags=spinlock_lock_irqsave(&stream_lock);
	m=stream_find(dev,address);
	bool owned=m!=NULL;
	if(m&&(m->address!=address||m->size!=size||m->direction!=direction||
		m->busy||m->active))m=NULL;
	if(m)m->busy=m->retiring=true;
	spinlock_unlock_irqrestore(&stream_lock,flags);
	if(!owned)return DMA_UNMAP_NONE;
	if(!m){
		/* Refused, so still mapped: the bounce page stays as it was. */
		if(bounce)dma_bounce_add(bounce,address);
		return DMA_UNMAP_RETAINED;
	}
	return stream_retire(m,bounce)?DMA_UNMAP_RETAINED:DMA_UNMAP_DONE;
}

bool dma_stream_sync(device*dev,dma_addr_t address,size_t size,dma_direction direction,bool for_cpu){
	dma_stream_mapping*m;
	void*cpu=NULL;
	uintn_t flags=spinlock_lock_irqsave(&stream_lock);
	m=stream_find(dev,address);
	bool owned=m!=NULL;
	if(m&&!m->busy&&!m->retiring&&m->direction==direction&&size&&
		address>=m->address&&address-m->address<m->size&&
		size<=m->size-(address-m->address)&&m->active!=UINT_MAX){
		m->active++;
		cpu=(uint8_t*)m->cpu+(address-m->address);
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
		m=stream_first(dev);
		if(m&&m->dev!=dev)m=NULL;
		if(m&&(m->busy||m->active)){
			spinlock_unlock_irqrestore(&stream_lock,flags);
			return EBUSY;
		}
		if(m)m->busy=m->retiring=true;
		spinlock_unlock_irqrestore(&stream_lock,flags);
		if(!m)return 0;
		int r=stream_retire(m,NULL);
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

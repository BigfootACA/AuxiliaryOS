/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/cache.h>
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/interaction/display/display-present.h>

struct gfx_bo_reservation{
	struct gfx_bo_reservation*next;
	spinlock lock;
	unsigned refs;
	file*memfd;
	dma_buffer_view*dma_owner;
	uint64_t offset,size;
	page**pages;
	size_t npages,page_offset;
	struct gfx_bo_page_span*page_index;
	size_t page_index_count;
	struct gfx2d_queue*writer_queue;
	uint64_t writer_sequence;
	bool present_held,exact;
};

static mutex gfx_bo_reservations_lock=mutex_initiator("gfx2d-reservations");
static gfx_bo_reservation*gfx_bo_reservations;

static file*gfx_bo_reservation_file(file*file){
	while(file&&file->alias_of)file=file->alias_of;
	return file;
}

static bool gfx_bo_page_ranges_overlap(page*const*left,size_t left_count,
	size_t left_offset,size_t left_size,page*const*right,size_t right_count,
	size_t right_offset,size_t right_size){
	uint64_t left_end=(uint64_t)left_offset+left_size;
	uint64_t right_end=(uint64_t)right_offset+right_size;
	if(!left||!right||!left_count||!right_count||left_end<left_offset||
		right_end<right_offset)return false;
	for(size_t i=0;i<left_count;i++){
		uint64_t page_start=(uint64_t)i*PAGE_SIZE;
		uint64_t page_end=page_start+PAGE_SIZE;
		uint64_t begin=MAX((uint64_t)left_offset,page_start);
		uint64_t end=MIN(left_end,page_end);
		if(begin>=end)continue;
		for(size_t j=0;j<right_count;j++){
			uint64_t other_start=(uint64_t)j*PAGE_SIZE;
			uint64_t other_end=other_start+PAGE_SIZE;
			uint64_t other_begin=MAX((uint64_t)right_offset,other_start);
			uint64_t other_finish=MIN(right_end,other_end);
			if(left[i]!=right[j]||other_begin>=other_finish)continue;
			if(MAX(begin-page_start,other_begin-other_start)<
				MIN(end-page_start,other_finish-other_start))return true;
		}
	}
	return false;
}

struct gfx_bo_page_span{
	page*page;
	uint32_t begin,end;
};

static bool gfx_bo_page_span_before(const struct gfx_bo_page_span*left,
	const struct gfx_bo_page_span*right){
	uintptr_t l=(uintptr_t)left->page,r=(uintptr_t)right->page;
	return l!=r?l<r:left->begin<right->begin;
}

static void gfx_bo_page_span_sift(struct gfx_bo_page_span*spans,size_t root,size_t count){
	for(;;){
		size_t child=root*2U+1U;
		struct gfx_bo_page_span swap;
		if(child>=count)return;
		if(child+1U<count&&gfx_bo_page_span_before(&spans[child],&spans[child+1U]))child++;
		if(!gfx_bo_page_span_before(&spans[root],&spans[child]))return;
		swap=spans[root],spans[root]=spans[child],spans[child]=swap;
		root=child;
	}
}

/* Heapsort: no allocation, and no worst case beyond n log n. */
static void gfx_bo_page_span_sort(struct gfx_bo_page_span*spans,size_t count){
	for(size_t i=count/2U;i>0;i--)gfx_bo_page_span_sift(spans,i-1U,count);
	for(size_t end=count;end>1U;end--){
		struct gfx_bo_page_span swap=spans[0];
		spans[0]=spans[end-1U],spans[end-1U]=swap;
		gfx_bo_page_span_sift(spans,0,end-1U);
	}
}

/* Without an index the slower pairwise check still answers correctly. */
static void gfx_bo_index_pages(gfx_bo*bo){
	uint64_t first=bo->offset%PAGE_SIZE,last=first+bo->size;
	struct gfx_bo_page_span*spans;
	size_t count=0;
	if(!bo->pages||!bo->npages)return;
	spans=calloc(bo->npages,sizeof(*spans));
	if(!spans)return;
	for(size_t i=0;i<bo->npages;i++){
		uint64_t start=(uint64_t)i*PAGE_SIZE;
		uint64_t begin=MAX(first,start),end=MIN(last,start+PAGE_SIZE);
		if(begin>=end)continue;
		spans[count++]=(struct gfx_bo_page_span){
			.page=bo->pages[i],.begin=(uint32_t)(begin-start),.end=(uint32_t)(end-start),
		};
	}
	gfx_bo_page_span_sort(spans,count);
	bo->page_index=spans;
	bo->page_index_count=count;
}

static bool gfx_bo_spans_overlap(
	const struct gfx_bo_page_span*left,size_t left_count,
	const struct gfx_bo_page_span*right,size_t right_count
){
	size_t i=0,j=0;
	if(!left||!right||!left_count||!right_count)return false;
	if((uintptr_t)left[left_count-1U].page<(uintptr_t)right[0].page||
		(uintptr_t)right[right_count-1U].page<(uintptr_t)left[0].page)return false;
	while(i<left_count&&j<right_count){
		uintptr_t l=(uintptr_t)left[i].page,r=(uintptr_t)right[j].page;
		size_t left_end=i,right_end=j;
		if(l<r){i++;continue;}
		if(r<l){j++;continue;}
		while(left_end<left_count&&left[left_end].page==left[i].page)left_end++;
		while(right_end<right_count&&right[right_end].page==right[j].page)right_end++;
		for(size_t x=i;x<left_end;x++)
			for(size_t y=j;y<right_end;y++)
				if(MAX(left[x].begin,right[y].begin)<MIN(left[x].end,right[y].end))return true;
		i=left_end,j=right_end;
	}
	return false;
}

static bool gfx_bo_page_index_overlap(const gfx_bo*a,const gfx_bo*b){
	return gfx_bo_spans_overlap(a->page_index,a->page_index_count,
		b->page_index,b->page_index_count);
}

static struct gfx_bo_page_span*gfx_bo_build_spans(
	page*const*pages,size_t npages,size_t page_offset,size_t size,size_t*out_count
){
	uint64_t first=page_offset,last=first+size;
	struct gfx_bo_page_span*spans;
	size_t count=0;
	*out_count=0;
	if(!pages||!npages)return NULL;
	spans=calloc(npages,sizeof(*spans));
	if(!spans)return NULL;
	for(size_t i=0;i<npages;i++){
		uint64_t start=(uint64_t)i*PAGE_SIZE;
		uint64_t begin=MAX(first,start),end=MIN(last,start+PAGE_SIZE);
		if(begin>=end)continue;
		spans[count++]=(struct gfx_bo_page_span){
			.page=pages[i],.begin=(uint32_t)(begin-start),.end=(uint32_t)(end-start),
		};
	}
	gfx_bo_page_span_sort(spans,count);
	*out_count=count;
	return spans;
}

static gfx_bo_reservation*gfx_bo_reservation_get(file*memfd,
	dma_buffer_view*dma_owner,uint64_t offset,uint64_t size,
	page*const*pages,size_t npages,size_t page_offset){
	gfx_bo_reservation*reservation;
	file*key=gfx_bo_reservation_file(memfd);
	size_t span_count=0;
	struct gfx_bo_page_span*spans=gfx_bo_build_spans(pages,npages,page_offset,size,&span_count);
	mutex_lock_uninterruptible(&gfx_bo_reservations_lock);
	for(reservation=gfx_bo_reservations;reservation;reservation=reservation->next){
		bool match;

		if (dma_owner)
			match = reservation->dma_owner &&
				reservation->dma_owner->owner == dma_owner->owner;
		else
			match = !reservation->dma_owner && reservation->memfd == key &&
				reservation->offset < size + offset &&
				offset < reservation->offset + reservation->size;
		/* Pinned pages are the exporter contract shared by DMA and SHM. */
		if(!match&&pages){
			if(spans&&reservation->page_index)
				match=gfx_bo_spans_overlap(reservation->page_index,
					reservation->page_index_count,spans,span_count);
			else
				match=gfx_bo_page_ranges_overlap(
					reservation->pages,reservation->npages,reservation->page_offset,
					reservation->size,pages,npages,page_offset,size);
		}
		if(match){
			bool same=dma_owner?
				(reservation->dma_owner&&
				 reservation->dma_owner->owner==dma_owner->owner&&
				 reservation->size==size&&reservation->npages==npages):
				(!reservation->dma_owner&&reservation->memfd==key&&
				 reservation->offset==offset&&reservation->size==size&&
				 reservation->npages==npages&&
				 reservation->page_offset==page_offset);
			if(!same)__atomic_store_n(&reservation->exact,false,__ATOMIC_RELEASE);
			reservation->refs++;
			mutex_unlock(&gfx_bo_reservations_lock);
			free(spans);
			return reservation;
		}
	}
	reservation=zalloc(sizeof(*reservation));
	if(reservation){
		spinlock_init(&reservation->lock);
		reservation->refs = 1;
		reservation->exact = true;
		reservation->memfd = key;
		reservation->dma_owner = dma_owner;
		reservation->offset = offset;
		reservation->size = size;
		reservation->page_offset = page_offset;
		reservation->npages = npages;
		reservation->page_index = spans;
		reservation->page_index_count = span_count;
		spans = NULL;
		reservation->next = gfx_bo_reservations;
		dma_buffer_get(dma_owner);
		if(npages){
			reservation->pages=calloc(npages,sizeof(*reservation->pages));
			if(!reservation->pages){
				dma_buffer_put(dma_owner);
				free(reservation->page_index);
				free(reservation);
				reservation=NULL;
			}else memcpy(reservation->pages,pages,npages*sizeof(*pages));
		}
		if(reservation)gfx_bo_reservations=reservation;
	}
	mutex_unlock(&gfx_bo_reservations_lock);
	free(spans);
	return reservation;
}

static void gfx_bo_reservation_put(gfx_bo_reservation*reservation){
	if(!reservation)return;
	mutex_lock_uninterruptible(&gfx_bo_reservations_lock);
	if(!--reservation->refs){
		for(gfx_bo_reservation**at=&gfx_bo_reservations;*at;at=&(*at)->next)
			if(*at==reservation){*at=reservation->next;break;}
		mutex_unlock(&gfx_bo_reservations_lock);
		free(reservation->pages);
		free(reservation->page_index);
		if(reservation->dma_owner)dma_buffer_put(reservation->dma_owner);
		free(reservation);
		return;
	}
	mutex_unlock(&gfx_bo_reservations_lock);
}

static int gfx_bo_size(uint32_t w,uint32_t h,size_t stride,color_format fmt,size_t*size){
	size_t bytes;
	if((fmt<FORMAT_RGB565||fmt>FORMAT_BGRA1010102)&&fmt!=FORMAT_A8)return ENOTSUP;
	bytes=fmt==FORMAT_A8?1:color_format_bytes(fmt);
	if(!w||!h||w>GFX2D_MAX_SIZE/bytes||stride<w*bytes)return EINVAL;
	if(stride>GFX2D_MAX_SIZE/h)return EOVERFLOW;
	*size=stride*h;
	return 0;
}

struct gfx_bo_dma_mapping{
	device *dev;
	dma_addr_t address;
	unsigned refs;
};

static mutex dma_mapping_lock = mutex_initiator("gfx2d-dma-map");

static int gfx_bo_dma_map_locked(gfx_bo *bo, device *dev, dma_addr_t *address)
{
	dma_addr_t dma;
	if (!bo || !dev || !address || !bo->cpu || !bo->size)
		return EINVAL;
	if (bo->dma) {
		if (bo->dma_device != dev)
			return ENOTSUP;
		if (bo->dma_mapping) {
			if (__atomic_load_n(&bo->dma_mapping->refs, __ATOMIC_RELAXED) == UINT_MAX)
				return EOVERFLOW;
			__atomic_add_fetch(&bo->dma_mapping->refs, 1U, __ATOMIC_RELAXED);
		} else {
			bo->dma_mapping = zalloc(sizeof(*bo->dma_mapping));
			if (!bo->dma_mapping)
				return ENOMEM;
			bo->dma_mapping->dev = dev;
			bo->dma_mapping->address = bo->dma_address;
			bo->dma_mapping->refs = 1;
		}
		*address = bo->dma_address;
		return 0;
	}
	if (bo->dma_mapping) {
		if (bo->dma_mapping->dev != dev ||
			__atomic_load_n(&bo->dma_mapping->refs, __ATOMIC_RELAXED) == UINT_MAX)
			return ENOTSUP;
		__atomic_add_fetch(&bo->dma_mapping->refs, 1U, __ATOMIC_RELAXED);
		*address = bo->dma_mapping->address;
		return 0;
	}
	dma = dma_map_single(dev, bo->cpu, bo->size, DMA_TO_DEVICE);
	if (dma == UINT64_MAX)
		return errno ?: EFAULT;
	bo->dma_mapping = zalloc(sizeof(*bo->dma_mapping));
	if (!bo->dma_mapping) {
		dma_unmap_single(dev, dma, bo->size, DMA_TO_DEVICE);
		return ENOMEM;
	}
	bo->dma_mapping->dev = dev;
	bo->dma_mapping->address = dma;
	bo->dma_mapping->refs = 1;
	bo->dma_address = dma;
	bo->dma_device = dev;
	*address = dma;
	return 0;
}

bool gfx_bo_scanout_eligible(const gfx_bo *bo, device *dev)
{
	return bo && dev && bo->dma && bo->dma_device == dev &&
		bo->dma_address != UINT64_MAX && bo->backing_valid && bo->pages &&
		bo->npages && bo->dma->pages == bo->pages && bo->dma->cpu == bo->cpu;
}

int gfx_bo_scanout_acquire(gfx_bo *bo, const void *owner)
{
	uintn_t flags;
	if (!bo || !owner || !bo->scanout_immutable)
		return ENOTSUP;
	if (!bo->scanout_lock_initialized)
		return EINVAL;
	flags = spinlock_lock_irqsave(&bo->scanout_lock);
	if (bo->scanout_owner && bo->scanout_owner != owner) {
		spinlock_unlock_irqrestore(&bo->scanout_lock, flags);
		return EBUSY;
	}
	if (bo->scanout_refs == UINT_MAX) {
		spinlock_unlock_irqrestore(&bo->scanout_lock, flags);
		return EOVERFLOW;
	}
	bo->scanout_owner = owner;
	bo->scanout_refs++;
	spinlock_unlock_irqrestore(&bo->scanout_lock, flags);
	return 0;
}

int gfx_bo_scanout_release(gfx_bo *bo, const void *owner)
{
	uintn_t flags;
	if (!bo || !owner || !bo->scanout_lock_initialized)
		return EINVAL;
	flags = spinlock_lock_irqsave(&bo->scanout_lock);
	if (!bo->scanout_refs || bo->scanout_owner != owner) {
		spinlock_unlock_irqrestore(&bo->scanout_lock, flags);
		return EACCES;
	}
	if (!--bo->scanout_refs)
		bo->scanout_owner = NULL;
	spinlock_unlock_irqrestore(&bo->scanout_lock, flags);
	return 0;
}

int gfx_bo_scanout_write_check(const gfx_bo *bo)
{
	uintn_t flags;
	int r = 0;

	if (!bo)
		return EINVAL;
	if (!bo->scanout_lock_initialized)
		return 0;
	flags = spinlock_lock_irqsave((spinlock *)&bo->scanout_lock);
	if (bo->scanout_refs)
		r = EBUSY;
	spinlock_unlock_irqrestore((spinlock *)&bo->scanout_lock, flags);
	return r;
}

static void gfx_bo_dma_unmap_locked(gfx_bo *bo, device *dev)
{
	gfx_bo_dma_mapping *mapping;
	if (!bo || !dev || !(mapping = bo->dma_mapping) || mapping->dev != dev ||
		!__atomic_load_n(&mapping->refs, __ATOMIC_ACQUIRE))
		return;
	if (__atomic_sub_fetch(&mapping->refs, 1U, __ATOMIC_ACQ_REL))
		return;
	if (!bo->dma)
		dma_unmap_single(dev, mapping->address, bo->size, DMA_TO_DEVICE);
	free(mapping);
	bo->dma_mapping = NULL;
	if (!bo->dma)
		bo->dma_address = UINT64_MAX,bo->dma_device = NULL;
}

int gfx_bo_dma_map(gfx_bo *bo, device *dev, dma_addr_t *address)
{
	int r;

	mutex_lock_uninterruptible(&dma_mapping_lock);
	r = gfx_bo_dma_map_locked(bo, dev, address);
	mutex_unlock(&dma_mapping_lock);
	return r;
}

void gfx_bo_dma_unmap(gfx_bo *bo, device *dev)
{
	mutex_lock_uninterruptible(&dma_mapping_lock);
	gfx_bo_dma_unmap_locked(bo, dev);
	mutex_unlock(&dma_mapping_lock);
}

int gfx_bo_import(const ipcbus_kshm*shm,uint32_t w,uint32_t h,size_t stride,color_format fmt,gfx_bo**out){
	gfx_bo*bo;
	page**pages;
	size_t size;
	unsigned seals;
	int r;
	if(!out||!shm||!shm->file)return EINVAL;
	*out=NULL;
	CHKRET(gfx_bo_size(w,h,stride,fmt,&size));
	if(size>shm->size||shm->offset>SHMEM_SIZE_MAX||size>SHMEM_SIZE_MAX-shm->offset)return EINVAL;
	CHKRET(shmem_get_seals(shm->file,&seals));
	if(!(seals&SHMEM_SEAL_SHRINK))return EPERM;
	if(shm->writable&&!(shm->file->flags&FILE_WRITE))return EACCES;
	if(!(bo=zalloc(sizeof(*bo))))return ENOMEM;
	*bo=(gfx_bo){.width=w,.height=h,.stride=stride,.size=size,.format=fmt,
		.offset=shm->offset,.refs=1,.writable=shm->writable,.uncached=file_mapping_uncached(shm->file)};
	spinlock_init(&bo->scanout_lock);
	bo->scanout_lock_initialized=true;
	r=shmem_kmap(shm->file,shm->offset,size,shm->writable,&bo->mapping,&bo->cpu);
	if(r)goto fail;
	bo->npages=round_up(shm->offset%PAGE_SIZE+size,PAGE_SIZE)/PAGE_SIZE;
	if(!(pages=calloc(bo->npages,sizeof(*pages)))){r=ENOMEM;goto fail;}
	bo->pages=pages;
	for(size_t i=0;i<bo->npages;i++){
		uintn_t addr=round_down((uintn_t)bo->cpu,PAGE_SIZE)+i*PAGE_SIZE;
		pages[i]=phys_to_page(mm_virt_to_phys(addr));
		if(!pages[i]){r=EFAULT;goto fail;}
	}
	bo->backing_valid=true;
	gfx_bo_index_pages(bo);
	file_ref(shm->file);
	bo->memfd=shm->file;
	bo->reservation=gfx_bo_reservation_get(bo->memfd,NULL,bo->offset,bo->size,
		bo->pages,bo->npages,bo->offset%PAGE_SIZE);
	if(!bo->reservation){r=ENOMEM;goto fail;}
	*out=bo;
	return 0;
fail:
	gfx_bo_put(bo);
	return r;
}

static int gfx_bo_allocate(uint32_t w,uint32_t h,size_t stride,color_format fmt,bool cached,gfx_bo**out){
	ipcbus_kshm shm={.writable=true};
	size_t size;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if(!stride)stride=(size_t)w*(fmt==FORMAT_A8?1:color_format_bytes(fmt));
	CHKRET(gfx_bo_size(w,h,stride,fmt,&size));
	shm.size=size;
	r=cached?shmem_file_create("gfx2d",size,FILE_READ|FILE_WRITE,&shm.file):
		shmem_file_create_uncached("gfx2d",size,FILE_READ|FILE_WRITE,&shm.file);
	if(r==ENOTSUP)r=shmem_file_create("gfx2d",size,FILE_READ|FILE_WRITE,&shm.file);
	if(r)return r;
	shmem_allow_sealing(shm.file);
	r=shmem_add_seals(shm.file,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW);
	if(!r)r=gfx_bo_import(&shm,w,h,stride,fmt,out);
	file_unref(shm.file);
	return r;
}

int gfx_bo_create(uint32_t w,uint32_t h,size_t stride,color_format fmt,gfx_bo**out){
	return gfx_bo_allocate(w,h,stride,fmt,false,out);
}

int gfx_bo_create_cached(uint32_t w,uint32_t h,size_t stride,color_format fmt,gfx_bo**out){
	return gfx_bo_allocate(w,h,stride,fmt,true,out);
}

int gfx_bo_create_private(uint32_t w,uint32_t h,size_t stride,color_format fmt,gfx_bo**out){
	int r=gfx_bo_create_cached(w,h,stride,fmt,out);
	if(!r)(*out)->cpu_managed=true;
	return r;
}

int gfx_bo_cpu_acquire(gfx_bo*bo){
	uintn_t flags;
	if(!bo)return 0;
	if (bo->scanout_lock_initialized) {
		flags = spinlock_lock_irqsave(&bo->scanout_lock);
		if (bo->scanout_refs) {
			spinlock_unlock_irqrestore(&bo->scanout_lock, flags);
			return EBUSY;
		}
		spinlock_unlock_irqrestore(&bo->scanout_lock, flags);
	}
	if(!bo->cpu_managed)return 0;
	int r=__atomic_load_n(&bo->cpu_error,__ATOMIC_ACQUIRE);
	if(r)return r;
	if(__atomic_load_n(&bo->gpu_dirty,__ATOMIC_ACQUIRE)){
		cache_inv_data(bo->cpu,bo->size);
		__atomic_store_n(&bo->gpu_dirty,false,__ATOMIC_RELEASE);
	}
	return 0;
}

int gfx_bo_import_dma(device*dev,void*cpu,dma_addr_t dma,size_t allocation,
	uint32_t w,uint32_t h,size_t stride,color_format fmt,gfx_bo**out){
	gfx_bo*bo;
	size_t size;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	CHKRET(gfx_bo_size(w,h,stride,fmt,&size));
	if(size>allocation)return EINVAL;
	if(!(bo=zalloc(sizeof(*bo))))return ENOMEM;
	*bo=(gfx_bo){.width=w,.height=h,.stride=stride,.size=size,.format=fmt,.refs=1,
		.writable=true,.scanout_immutable=true};
	spinlock_init(&bo->scanout_lock);
	bo->scanout_lock_initialized=true;
	r=dma_buffer_acquire(dev,cpu,dma,size,&bo->dma);
	if(r){gfx_bo_put(bo);return r;}
	bo->cpu=bo->dma->cpu,bo->pages=bo->dma->pages,bo->npages=bo->dma->npages;
	bo->dma_address=dma,bo->dma_device=dev;
	bo->uncached=bo->dma->uncached,bo->backing_valid=true;
	gfx_bo_index_pages(bo);
	bo->reservation=gfx_bo_reservation_get(NULL,bo->dma,0,bo->size,
		bo->pages,bo->npages,0);
	if(!bo->reservation){r=ENOMEM;gfx_bo_put(bo);return r;}
	*out=bo;
	return 0;
}

bool gfx_bo_rect_valid(const gfx_bo*bo,const struct gfx2d_rect*r){
	size_t bytes,offset,span;
	if(!bo||!r||!bo->cpu||((bo->format<FORMAT_RGB565||bo->format>FORMAT_BGRA1010102)&&
		bo->format!=FORMAT_A8))return false;
	bytes=bo->format==FORMAT_A8?1:color_format_bytes(bo->format);
	if(!bo->width||!bo->height||bo->width>GFX2D_MAX_SIZE/bytes||
		bo->stride<bo->width*bytes||bo->stride>GFX2D_MAX_SIZE/bo->height||
		bo->size<bo->stride*bo->height)return false;
	if(bo->memfd||bo->mapping||bo->dma||bo->pages||bo->npages){
		if(!bo->pages||!bo->npages||!bo->backing_valid)return false;
		if(bo->dma){
			if(bo->memfd||bo->mapping||bo->offset||bo->cpu!=bo->dma->cpu||
				bo->pages!=bo->dma->pages||bo->size!=bo->dma->size||
				!bo->dma_device||bo->dma_address==UINT64_MAX)return false;
		}else if(!bo->memfd||!bo->mapping)return false;
		offset=(size_t)(bo->offset%PAGE_SIZE);
		if(bo->size>SIZE_MAX-offset)return false;
		span=offset+bo->size;
		if(span>SIZE_MAX-(PAGE_SIZE-1U)||bo->npages!=round_up(span,PAGE_SIZE)/PAGE_SIZE)return false;
		/* Imports pin and validate the immutable page inventory once. */
	}
	return r->w&&r->h&&r->x<bo->width&&r->y<bo->height&&
		r->w<=bo->width-r->x&&r->h<=bo->height-r->y;
}

void gfx_bo_get(gfx_bo*bo){
	if(bo)__atomic_add_fetch(&bo->refs,1U,__ATOMIC_RELAXED);
}

void gfx_bo_put(gfx_bo*bo){
	if(!bo||__atomic_sub_fetch(&bo->refs,1U,__ATOMIC_ACQ_REL))return;
	if (bo->dma_mapping) {
		while (bo->dma_mapping)
			gfx_bo_dma_unmap(bo, bo->dma_mapping->dev);
	}
	gfx_bo_reservation_put(bo->reservation);
	gfx_bo_release_mappings(bo);
	if(bo->mapping)shmem_kunmap(bo->mapping);
	if(bo->memfd)file_unref(bo->memfd);
	if(bo->dma)dma_buffer_put(bo->dma);
	else free((void*)bo->pages);
	free(bo->page_index);
	free(bo);
}

bool gfx_bo_alias(const gfx_bo*a,const gfx_bo*b){
	if(!a||!b)return false;
	if(a==b)return true;
	if(a->reservation&&b->reservation&&a->reservation!=b->reservation&&
		__atomic_load_n(&a->reservation->exact,__ATOMIC_ACQUIRE)&&
		__atomic_load_n(&b->reservation->exact,__ATOMIC_ACQUIRE))
		return false;
	if(a->page_index&&b->page_index){
		if(gfx_bo_page_index_overlap(a,b))return true;
	}else if(gfx_bo_page_ranges_overlap(a->pages,a->npages,a->offset%PAGE_SIZE,
		a->size,b->pages,b->npages,b->offset%PAGE_SIZE,b->size))return true;
	if(a->dma&&b->dma&&a->dma->owner==b->dma->owner)return true;
	return a->memfd&&b->memfd&&gfx_bo_reservation_file(a->memfd)==
		gfx_bo_reservation_file(b->memfd)&&
		a->offset<b->offset+b->size&&b->offset<a->offset+a->size;
}

static int gfx_bo_present_claim_locked(gfx_bo*bo,display_fence*acquire,
	bool legacy){
	gfx_bo_reservation *reservation;
	int r=0;
	if(!bo||!bo->reservation)return 0;
	reservation = bo->reservation;
	if(reservation->present_held)r=EBUSY;
	else if(reservation->writer_queue&&(!acquire||
		(!legacy&&!display_fence_covers_writer(acquire,
			reservation->writer_queue,reservation->writer_sequence))))r=EINVAL;
	else reservation->present_held=true;
	return r;
}

int gfx_bo_present_claim_fence(gfx_bo*bo,display_fence*acquire){
	uintn_t flags;
	if(!bo||!bo->reservation)return 0;
	flags=spinlock_lock_irqsave(&bo->reservation->lock);
	int r=gfx_bo_present_claim_locked(bo,acquire,false);
	spinlock_unlock_irqrestore(&bo->reservation->lock,flags);
	return r;
}

int gfx_bo_present_claim(gfx_bo*bo,bool has_acquire){
	uintn_t flags;
	if(!bo||!bo->reservation)return 0;
	flags=spinlock_lock_irqsave(&bo->reservation->lock);
	int r=gfx_bo_present_claim_locked(bo,NULL,false);
	if(r==0&&has_acquire&&bo->reservation->writer_queue)r=EINVAL;
	spinlock_unlock_irqrestore(&bo->reservation->lock,flags);
	return r;
}

void gfx_bo_present_release(gfx_bo*bo){
	uintn_t flags;
	if(!bo||!bo->reservation)return;
	flags=spinlock_lock_irqsave(&bo->reservation->lock);
	bo->reservation->present_held=false;
	spinlock_unlock_irqrestore(&bo->reservation->lock,flags);
}

int gfx_bo_write_reserve(gfx_bo*bo,gfx2d_queue*queue,uint64_t sequence){
	int r=0;
	uintn_t flags;
	if(!bo||!queue||!sequence)return EINVAL;
	if(!bo->reservation)return 0;
	flags=spinlock_lock_irqsave(&bo->reservation->lock);
	if(bo->reservation->present_held)r=EBUSY;
	else if(bo->reservation->writer_queue&&bo->reservation->writer_queue!=queue)r=EINVAL;
	else bo->reservation->writer_queue=queue,bo->reservation->writer_sequence=sequence;
	spinlock_unlock_irqrestore(&bo->reservation->lock,flags);
	return r;
}

void gfx_bo_write_complete(gfx_bo*bo,gfx2d_queue*queue,uint64_t sequence){
	uintn_t flags;
	if(!bo||!bo->reservation)return;
	flags=spinlock_lock_irqsave(&bo->reservation->lock);
	if(bo->reservation->writer_queue==queue&&bo->reservation->writer_sequence==sequence)
		bo->reservation->writer_queue=NULL,bo->reservation->writer_sequence=0;
	spinlock_unlock_irqrestore(&bo->reservation->lock,flags);
}

void gfx_bo_write_snapshot(gfx_bo*bo,gfx2d_write_reservation*state){
	uintn_t flags;
	if(!state){return;}
	*state=(gfx2d_write_reservation){0};
	if(!bo||!bo->reservation)return;
	flags=spinlock_lock_irqsave(&bo->reservation->lock);
	state->queue=bo->reservation->writer_queue;
	state->sequence=bo->reservation->writer_sequence;
	spinlock_unlock_irqrestore(&bo->reservation->lock,flags);
}

void gfx_bo_write_restore(gfx_bo*bo,const gfx2d_write_reservation*state){
	uintn_t flags;
	if(!bo||!bo->reservation||!state)return;
	flags=spinlock_lock_irqsave(&bo->reservation->lock);
	bo->reservation->writer_queue=state->queue;
	bo->reservation->writer_sequence=state->sequence;
	spinlock_unlock_irqrestore(&bo->reservation->lock,flags);
}

void gfx_bo_write_restore_if(gfx_bo*bo,gfx2d_queue*queue,uint64_t sequence,
	const gfx2d_write_reservation*state){
	uintn_t flags;
	if(!bo||!bo->reservation||!state)return;
	flags=spinlock_lock_irqsave(&bo->reservation->lock);
	if(bo->reservation->writer_queue==queue&&
		bo->reservation->writer_sequence==sequence){
		bo->reservation->writer_queue=state->queue;
		bo->reservation->writer_sequence=state->sequence;
	}
	spinlock_unlock_irqrestore(&bo->reservation->lock,flags);
}

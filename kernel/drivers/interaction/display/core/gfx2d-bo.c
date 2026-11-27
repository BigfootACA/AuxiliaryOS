/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/cache.h>
#include<kernel/interaction/display/gfx2d.h>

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
	file_ref(shm->file);
	bo->memfd=shm->file;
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
	gfx_bo_release_mappings(bo);
	if(bo->mapping)shmem_kunmap(bo->mapping);
	if(bo->memfd)file_unref(bo->memfd);
	if(bo->dma)dma_buffer_put(bo->dma);
	else free((void*)bo->pages);
	free(bo);
}

bool gfx_bo_alias(const gfx_bo*a,const gfx_bo*b){
	if(!a||!b)return false;
	if(a==b)return true;
	if(a->dma&&b->dma&&a->dma->owner==b->dma->owner)return true;
	return a->memfd&&b->memfd&&a->memfd->private==b->memfd->private&&
		a->offset<b->offset+b->size&&b->offset<a->offset+a->size;
}

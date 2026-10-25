/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/mm/memory.h>
#include<kernel/interaction/display/gfx2d.h>

static int gfx_bo_size(uint32_t w,uint32_t h,size_t stride,color_format fmt,size_t*size){
	size_t bytes;
	if(fmt<FORMAT_RGB565||fmt>FORMAT_BGRA1010102)return ENOTSUP;
	bytes=color_format_bytes(fmt);
	if(!w||!h||w>GFX2D_MAX_SIZE/bytes||stride<w*bytes)return EINVAL;
	if(stride>GFX2D_MAX_SIZE/h)return EOVERFLOW;
	*size=stride*h;
	return 0;
}

int gfx_bo_import(const ipcbus_kshm*shm,uint32_t w,uint32_t h,size_t stride,color_format fmt,gfx_bo**out){
	gfx_bo*bo;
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
		.offset=shm->offset,.refs=1,.writable=shm->writable};
	r=shmem_kmap(shm->file,shm->offset,size,shm->writable,&bo->mapping,&bo->cpu);
	if(r)goto fail;
	bo->npages=round_up(shm->offset%PAGE_SIZE+size,PAGE_SIZE)/PAGE_SIZE;
	if(!(bo->pages=calloc(bo->npages,sizeof(*bo->pages)))){r=ENOMEM;goto fail;}
	for(size_t i=0;i<bo->npages;i++){
		uintn_t addr=round_down((uintn_t)bo->cpu,PAGE_SIZE)+i*PAGE_SIZE;
		bo->pages[i]=phys_to_page(mm_virt_to_phys(addr));
		if(!bo->pages[i]){r=EFAULT;goto fail;}
	}
	file_ref(shm->file);
	bo->memfd=shm->file;
	*out=bo;
	return 0;
fail:
	gfx_bo_put(bo);
	return r;
}

int gfx_bo_create(uint32_t w,uint32_t h,size_t stride,color_format fmt,gfx_bo**out){
	ipcbus_kshm shm={.writable=true};
	size_t size;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if(!stride)stride=(size_t)w*color_format_bytes(fmt);
	CHKRET(gfx_bo_size(w,h,stride,fmt,&size));
	shm.size=size;
	CHKRET(shmem_file_create("gfx2d",size,FILE_READ|FILE_WRITE,&shm.file));
	shmem_allow_sealing(shm.file);
	r=shmem_add_seals(shm.file,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW);
	if(!r)r=gfx_bo_import(&shm,w,h,stride,fmt,out);
	file_unref(shm.file);
	return r;
}

void gfx_bo_get(gfx_bo*bo){
	if(bo)__atomic_add_fetch(&bo->refs,1U,__ATOMIC_RELAXED);
}

void gfx_bo_put(gfx_bo*bo){
	if(!bo||__atomic_sub_fetch(&bo->refs,1U,__ATOMIC_ACQ_REL))return;
	if(bo->mapping)shmem_kunmap(bo->mapping);
	if(bo->memfd)file_unref(bo->memfd);
	free(bo->pages);
	free(bo);
}

bool gfx_bo_alias(const gfx_bo*a,const gfx_bo*b){
	if(!a||!b)return false;
	if(a==b)return true;
	return a->memfd&&b->memfd&&a->memfd->private==b->memfd->private&&
		a->offset<b->offset+b->size&&b->offset<a->offset+a->size;
}

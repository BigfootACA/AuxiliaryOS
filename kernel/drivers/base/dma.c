/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Direct-mapped DMA support
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/cache.h>
#include<kernel/memory.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/driver.h>
#include<kernel/dma.h>
#include<platform.h>

/*
 * Probe runs with the device lock held, so this has to use the unlocked
 * accessor: taking dev->lock again here would deadlock the first driver
 * that allocates DMA memory from its own probe.
 */
bool dma_is_coherent(device*dev){
	fdt tree;
	int node,len;
	if(unlikely(!dev||(tree=device_get_fdt_locked(dev))==NULL))return false;
	node=dev->of.node;
	while(node>=0){
		if(fdt_getprop(tree,node,"dma-coherent",&len))return true;
		node=fdt_parent_offset(tree,node);
	}
	return false;
}

static void dma_for_device(device*dev,void*cpu,size_t size,dma_direction dir){
	if(unlikely(!cpu||size==0))return;
	if(dma_is_coherent(dev)){
		mem_barrier();
		return;
	}
	switch(dir){
		case DMA_TO_DEVICE:cache_wb_data(cpu,size);break;
		case DMA_FROM_DEVICE:
		case DMA_BIDIRECTIONAL:cache_wb_inv_data(cpu,size);break;
	}
}

static void dma_for_cpu(device*dev,void*cpu,size_t size,dma_direction dir){
	if(unlikely(!cpu||size==0))return;
	if(dma_is_coherent(dev)){
		mem_barrier();
		return;
	}
	if(dir==DMA_FROM_DEVICE||dir==DMA_BIDIRECTIONAL)
		cache_inv_data(cpu,size);
	else mem_barrier();
}

void*dma_alloc_coherent(device*dev,size_t size,dma_addr_t*dma){
	void*cpu;
	uintn_t phys;
	if(dma)*dma=UINT64_MAX;
	if(unlikely(!dma||size==0||size>SIZE_MAX-(PAGE_SIZE-1)))return NULL;
	if(unlikely(!(cpu=mm_mem_alloc_align(PAGE_SIZE,round_up(size,PAGE_SIZE)))))return NULL;
	memzero(cpu,round_up(size,PAGE_SIZE));
	phys=mm_virt_to_phys((uintn_t)cpu);
	if(unlikely(phys==UINTN_MAX)){
		mm_mem_free(cpu);
		return NULL;
	}
	*dma=(dma_addr_t)phys;
	dma_for_device(dev,cpu,size,DMA_BIDIRECTIONAL);
	return cpu;
}

void dma_free_coherent(device*dev,size_t size,void*cpu,dma_addr_t dma){
	(void)dma;
	if(unlikely(!cpu))return;
	dma_for_cpu(dev,cpu,size,DMA_BIDIRECTIONAL);
	mm_mem_free(cpu);
}

dma_addr_t dma_map_single(device*dev,void*cpu,size_t size,dma_direction dir){
	uintn_t phys;
	if(unlikely(!cpu||size==0))return UINT64_MAX;
	phys=mm_virt_to_phys((uintn_t)cpu);
	if(unlikely(phys==UINTN_MAX))return UINT64_MAX;
	dma_for_device(dev,cpu,size,dir);
	return (dma_addr_t)phys;
}

void dma_unmap_single(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	dma_sync_single_for_cpu(dev,dma,size,dir);
}

void dma_sync_single_for_cpu(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	uintn_t cpu;
	if(unlikely(dma>UINTN_MAX||size==0))return;
	cpu=mm_phys_to_virt((uintn_t)dma);
	if(unlikely(cpu==0||cpu==UINTN_MAX))return;
	dma_for_cpu(dev,(void*)cpu,size,dir);
}

void dma_sync_single_for_device(device*dev,dma_addr_t dma,size_t size,dma_direction dir){
	uintn_t cpu;
	if(unlikely(dma>UINTN_MAX||size==0))return;
	cpu=mm_phys_to_virt((uintn_t)dma);
	if(unlikely(cpu==0||cpu==UINTN_MAX))return;
	dma_for_device(dev,(void*)cpu,size,dir);
}

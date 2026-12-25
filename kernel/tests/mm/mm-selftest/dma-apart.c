/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"
#include<kernel/soc/dma.h>

#define DMA_BYTES 255U

/* A device sees physical memory: what it reads and writes there reaches a buffer whose pages are apart. */
void test_dma_apart(void){
	page*block=alloc_pages(1);
	uint8_t*map=NULL,*device;
	struct device*limited;
	dma_addr_t address;
	bool ok=true;
	if(block)page_split(block,1);
	if(block)map=vmap_pages((page*[]){block+1,block},2,(memory_map_flags){.num=MEM_FLAG_RW});
	if(!map){
		check(false,"map two pages the wrong way round");
		goto out;
	}
	uint8_t*buffer=map+PAGE_SIZE-DMA_BYTES/2;
	for(size_t i=0;i<DMA_BYTES;i++)buffer[i]=(uint8_t)i;
	address=dma_map_single(NULL,buffer,DMA_BYTES,DMA_BIDIRECTIONAL);
	check(address!=UINT64_MAX,"a small buffer over two pages apart maps for DMA");
	if(address==UINT64_MAX)goto out;
	device=(uint8_t*)mm_phys_to_virt((uintn_t)address);
	for(size_t i=0;i<DMA_BYTES;i++)ok&=device[i]==(uint8_t)i;
	check(ok,"the device reads the whole buffer in one run");
	device[0]=0xa1,device[DMA_BYTES-1]=0xa2;
	dma_sync_single_for_cpu(NULL,address,DMA_BYTES,DMA_BIDIRECTIONAL);
	check(buffer[0]==0xa1&&buffer[DMA_BYTES-1]==0xa2,"a sync brings what the device wrote");
	buffer[1]=0xb1;
	dma_sync_single_for_device(NULL,address,DMA_BYTES,DMA_BIDIRECTIONAL);
	check(device[1]==0xb1,"a sync takes what the CPU wrote");
	device[2]=0xa3;
	dma_unmap_single(NULL,address,DMA_BYTES,DMA_BIDIRECTIONAL);
	check(buffer[2]==0xa3&&buffer[3]==3,"the end of the mapping brings the rest and keeps what was left alone");
	address=dma_map_single(NULL,buffer,DMA_BYTES,DMA_FROM_DEVICE);
	check(address!=UINT64_MAX,"it maps for a device that only writes");
	if(address!=UINT64_MAX){
		device=(uint8_t*)mm_phys_to_virt((uintn_t)address);
		device[4]=0xc4;
		dma_unmap_single(NULL,address,DMA_BYTES,DMA_FROM_DEVICE);
		check(buffer[4]==0xc4&&buffer[5]==5,"what it wrote arrives and what it did not write stays");
	}
	address=dma_map_single(NULL,buffer,DMA_BYTES,DMA_TO_DEVICE);
	if(address!=UINT64_MAX){
		device=(uint8_t*)mm_phys_to_virt((uintn_t)address);
		device[6]=0xc6;
		dma_unmap_single(NULL,address,DMA_BYTES,DMA_TO_DEVICE);
	}
	check(address!=UINT64_MAX&&buffer[6]==6,"nothing comes back from a device that only reads");
	limited=zalloc(sizeof(*limited));
	if(limited){
		strncpy(limited->id,"dma-apart",sizeof(limited->id)-1);
		spinlock_init(&limited->lock);
		/* No page is that low, so there is none to go by. */
		limited->dma_mask=PAGE_SIZE-1;
		address=dma_map_single(limited,buffer,DMA_BYTES,DMA_BIDIRECTIONAL);
		check(address==UINT64_MAX&&buffer[0]==0xa1&&buffer[7]==7,
			"without a page to go by the mapping fails and leaves the buffer alone");
		free(limited);
	}else check(false,"allocate a device");
	address=dma_map_single(NULL,map,2*PAGE_SIZE,DMA_TO_DEVICE);
	check(address==UINT64_MAX,"a large mapping over pages apart is refused, not mapped wrong");
	if(address!=UINT64_MAX)dma_unmap_single(NULL,address,2*PAGE_SIZE,DMA_TO_DEVICE);
	out:
	if(map)vfree(map);
	if(block)free_page(block),free_page(block+1);
}

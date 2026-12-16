// SPDX-License-Identifier: GPL-2.0-only
/*
 * Memory the firmware shares with the host: the HFI queue table and rings,
 * then the 4 KiB SFR (and on Venus the QDSS area), in one uncached DMA
 * allocation as large as the UC region the VPU is told, which it reaches through
 * its IOMMU at a 32-bit address (design §5.1). The content-protected window
 * of the SoC table is the secure context banks' address space, so it is
 * kept out of the device's address allocation first (venus/firmware.c:
 * "the non-secure context bank is placed contiguously right after the
 * Content Protection region").
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>
#include"vcodec-internal.h"

#define SFR_BYTES 4096U

/* Linux venus limits its device to 0xe0000000 (sdm845_res dma_mask), iris to 32 bits. */
static uint64_t dma_limit(const vcodec_soc*soc){
	return soc->hfi==VCODEC_HFI_GEN1?0xdfffffffULL:0xffffffffULL;
}

static void keep_out_cp(vcodec_core*core){
	uint64_t start=round_down((uint64_t)core->soc->cp.cp_start,PAGE_SIZE);
	uint64_t end=round_up((uint64_t)core->soc->cp.cp_start+core->soc->cp.cp_size,PAGE_SIZE);
	int r;
	if(end<=start)return;
	r=iommu_reserve_iova_device(core->dev,start,(size_t)(end-start));
	/* No IOMMU translation (ENOTSUP), or the tree reserved it already: the check below decides. */
	if(r&&r!=ENOTSUP)dev_debug(core->dev,"content-protected window %#"FMT_H64"..%#"FMT_H64" not reserved: %d",start,end,r);
}

size_t vcodec_hfi_memory_size(const vcodec_soc*soc,size_t*queues){
	const vcodec_queue_layout*layout=soc&&soc->hfi==VCODEC_HFI_GEN1?&vcodec_queue_layout_gen1:&vcodec_queue_layout_gen2;
	size_t q=vcodec_queue_mem_size(layout);
	if(queues)*queues=q;
	/* Everything the UC region spans is backed, its 1 MiB rounding included. */
	return MAX((size_t)vcodec_uc_region_size(soc),q+SFR_BYTES);
}

void vcodec_sfr_init(void*sfr){
	/* venus_interface_queues_init and iris_hfi_queues_init: buf_size first. */
	if(sfr)*(volatile uint32_t*)sfr=SFR_BYTES;
}

int vcodec_hfi_memory_get(vcodec_core*core){
	dma_addr_t dma;
	size_t queues,bytes;
	void*cpu;
	int r;
	if(!core||!core->dev||!core->soc)return EINVAL;
	if(core->queue_mem)return 0;
	bytes=vcodec_hfi_memory_size(core->soc,&queues);
	if((r=dma_set_mask_and_coherent(core->dev,dma_limit(core->soc))))return r;
	keep_out_cp(core);
	if(!(cpu=dma_alloc_coherent(core->dev,bytes,&dma)))return errno?:ENOMEM;
	if(dma<(uint64_t)core->soc->cp.cp_start+core->soc->cp.cp_size||dma>dma_limit(core->soc)-(bytes-1U)){
		dev_warn(core->dev,"HFI queues at %#"FMT_H64" fall in the content-protected or out-of-range space",(uint64_t)dma);
		dma_free_coherent(core->dev,bytes,cpu,dma);
		return ERANGE;
	}
	memset(cpu,0,bytes);
	vcodec_sfr_init((uint8_t*)cpu+queues);
	core->queue_mem=cpu;
	core->queue_size=queues;
	core->queue_iova=dma;
	core->sfr_iova=dma+queues;
	core->sfr_mem=(uint8_t*)cpu+queues;
	core->shared_bytes=bytes;
	core->queue_owned=true;
	return 0;
}

void vcodec_hfi_memory_put(vcodec_core*core){
	if(!core||!core->queue_owned)return;
	dma_free_coherent(core->dev,core->shared_bytes,core->queue_mem,(dma_addr_t)core->queue_iova);
	core->queue_mem=core->sfr_mem=NULL;
	core->queue_size=core->shared_bytes=0;
	core->queue_iova=core->sfr_iova=0;
	core->queue_owned=false;
}

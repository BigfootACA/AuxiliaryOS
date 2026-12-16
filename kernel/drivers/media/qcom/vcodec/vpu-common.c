// SPDX-License-Identifier: GPL-2.0-only
/* Register access shared by the VPU generations; a selftest may stand in for the hardware. */
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include"vcodec-internal.h"

#define SFR_BYTES 4096U
#define QDSS_BYTES 4096U
#define UC_REGION_ALIGN 0x100000U

uint32_t vcodec_readl(vcodec_core*core,uint32_t offset){
	if(core->io&&core->io->read)return core->io->read(core->io->context,offset);
	return mmio_read32(core->regs+offset);
}

void vcodec_writel(vcodec_core*core,uint32_t offset,uint32_t value){
	if(core->io&&core->io->write)core->io->write(core->io->context,offset,value);
	else mmio_write32(core->regs+offset,value);
}

void vcodec_delay_us(vcodec_core*core,unsigned microseconds){
	if(!core->io)usleep(microseconds);
	else if(core->io->delay)core->io->delay(core->io->context,microseconds);
}

int vcodec_poll(
	vcodec_core*core,uint32_t offset,uint32_t mask,uint32_t want,unsigned interval_us,unsigned timeout_us,uint32_t*value
){
	unsigned waited=0;
	uint32_t v;
	if(!interval_us)interval_us=1;
	for(;;){
		v=vcodec_readl(core,offset);
		if((v&mask)==want)break;
		if(waited>=timeout_us){
			if(value)*value=v;
			return ETIMEDOUT;
		}
		vcodec_delay_us(core,interval_us);
		waited+=interval_us;
	}
	if(value)*value=v;
	return 0;
}

/*
 * The firmware's UC region spans the queue table, the queues and the 4 KiB
 * SFR, and on Venus also the 4 KiB QDSS area, rounded to 1 MiB
 * (iris/iris_vpu_common.c:51-58, venus/hfi_venus.c:86-95).
 */
uint32_t vcodec_uc_region_size(const vcodec_soc*soc){
	bool gen1=soc&&soc->hfi==VCODEC_HFI_GEN1;
	size_t bytes=vcodec_queue_mem_size(gen1?&vcodec_queue_layout_gen1:&vcodec_queue_layout_gen2);
	bytes+=SFR_BYTES+(gen1?QDSS_BYTES:0);
	return (uint32_t)round_up(bytes,(size_t)UC_REGION_ALIGN);
}

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner Crypto Engine hardware task handling, based on Linux sun8i-ce.
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/dma.h>
#include<kernel/task/sync.h>
#include<platform.h>
#include"sun8i-ce.h"

int sun8i_ce_dma_alloc(sun8i_ce*ce,ce_dma_buffer*buffer,size_t size){
	if(unlikely(!ce||!buffer||!size))return EINVAL;
	buffer->cpu=dma_alloc_coherent(ce->dev,size,&buffer->dma);
	if(!buffer->cpu)return errno?:ENOMEM;
	buffer->size=size;
	memzero(buffer->cpu,size);
	if((ce->variant->word_addresses&&((buffer->dma&3U)||buffer->dma/4U>UINT32_MAX))||(!ce->variant->word_addresses&&buffer->dma>UINT32_MAX)){
		dma_free_coherent(ce->dev,size,buffer->cpu,buffer->dma);
		memzero(buffer,sizeof(*buffer));
		return EOVERFLOW;
	}
	return 0;
}

void sun8i_ce_dma_free(sun8i_ce*ce,ce_dma_buffer*buffer){
	if(!ce||!buffer||!buffer->cpu)return;
	memzero(buffer->cpu,buffer->size);
	dma_free_coherent(ce->dev,buffer->size,buffer->cpu,buffer->dma);
	memzero(buffer,sizeof(*buffer));
}

uint32_t sun8i_ce_dma_address(sun8i_ce*ce,const ce_dma_buffer*buffer){
	if(ce->variant->word_addresses)return (uint32_t)(buffer->dma/4U);
	return (uint32_t)buffer->dma;
}

bool sun8i_ce_irq(unsigned irq,void*arg){
	sun8i_ce*ce=arg;
	uint32_t status;
	bool handled=false;
	(void)irq;
	if(unlikely(!ce))return false;
	status=mmio_read32(ce->base+CE_ISR)&((1U<<CE_MAX_FLOWS)-1U);
	if(!status)return false;
	mmio_write32(ce->base+CE_ISR,status);
	for(unsigned flow=0;flow<CE_MAX_FLOWS;flow++)if(status&BIT(flow)){
		ce->pending[flow]=false;
		complete(&ce->completions[flow]);
		handled=true;
	}
	return handled;
}

int sun8i_ce_run_task(sun8i_ce*ce,unsigned flow,ce_dma_buffer*task_buffer){
	ce_task*task=task_buffer?task_buffer->cpu:NULL;
	uint32_t value,error;
	int r;
	if(unlikely(!ce||flow>=CE_MAX_FLOWS||!task))return EINVAL;
	value=mmio_read32(ce->base+CE_ICR);
	mmio_write32(ce->base+CE_ICR,value|BIT(flow));
	mmio_write32(ce->base+CE_ISR,BIT(flow));
	completion_reinit(&ce->completions[flow]);
	ce->pending[flow]=true;
	mmio_write32(ce->base+CE_TDQ,sun8i_ce_dma_address(ce,task_buffer));
	mem_barrier();
	mmio_write32(ce->base+CE_TLR,1U|((task->common&UINT32_C(0x7f))<<8));
	r=wait_for_completion_timeout(&ce->completions[flow],CE_TIMEOUT_MS);
	if(r){
		ce->pending[flow]=false;
		return r;
	}
	if(ce->pending[flow])return ETIMEDOUT;
	error=mmio_read32(ce->base+CE_ESR);
	if(ce->variant->esr_type==CE_ESR_NIBBLE)error=(error>>(flow*4U))&0xfU;
	else if(ce->variant->esr_type==CE_ESR_H6)error=(error>>(flow*8U))&0xffU;
	return error?EIO:0;
}

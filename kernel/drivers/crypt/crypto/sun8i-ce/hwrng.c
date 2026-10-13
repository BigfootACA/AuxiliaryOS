/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner Crypto Engine TRNG, based on Linux sun8i-ce.
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/task/sync.h>
#include"sun8i-ce.h"

static int ce_hwrng_read(hwrng_device*core,void*buffer,size_t maximum,size_t*actual){
	sun8i_ce*ce=core?core->private:NULL;
	ce_dma_buffer task_buffer={0},destination={0};
	ce_task*task;
	size_t requested,todo;
	int r;
	if(unlikely(!ce||!buffer||!actual||!maximum))return EINVAL;
	*actual=0;
	requested=MIN(maximum,(size_t)CE_MAX_TRNG_READ);
	/* The CE requires an additional 32-byte generation block for exact multiples. */
	todo=(requested+32U)&~(size_t)31U;
	if((r=mutex_lock(&ce->hardware_lock))!=0)return r;
	if((r=sun8i_ce_dma_alloc(ce,&task_buffer,sizeof(ce_task)))!=0)goto out;
	if((r=sun8i_ce_dma_alloc(ce,&destination,todo))!=0)goto out;
	task=task_buffer.cpu;
	task->id=3;
	task->common=ce->variant->trng_algorithm|CE_COMM_INT;
	if(ce->variant->trng_length_bytes)task->data_length=(uint32_t)todo;
	else task->data_length=(uint32_t)(todo/4U);
	task->destination[0]=(ce_sginfo){
		.addr=sun8i_ce_dma_address(ce,&destination),
		.len=(uint32_t)(todo/4U),
	};
	if((r=sun8i_ce_run_task(ce,3,&task_buffer))==0){
		memcpy(buffer,destination.cpu,requested);
		*actual=requested;
	}
out:
	sun8i_ce_dma_free(ce,&destination);
	sun8i_ce_dma_free(ce,&task_buffer);
	mutex_unlock(&ce->hardware_lock);
	return r;
}

const hwrng_ops sun8i_ce_hwrng_ops={.read=ce_hwrng_read};

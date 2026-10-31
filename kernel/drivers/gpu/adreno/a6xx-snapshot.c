/* SPDX-License-Identifier: GPL-2.0-only */
#include"a6xx.h"

#define SNAPSHOT_SCRIPT 64U
#define SNAPSHOT_DATA 2048U

static int snapshot(adreno_exec*exec,const uint32_t*regs,uint32_t*values,unsigned count){
	uint32_t power,status,selector=UINT32_MAX;
	unsigned used=0;
	int error;
	if(!exec||!exec->config)return EINVAL;
	if(__atomic_load_n(&exec->irq_error,__ATOMIC_ACQUIRE))return EIO;
	const adreno_mem*mem=&exec->config->memstore;
	if(!regs||!values||!count||count>96U||
		!adreno_memory_valid(mem,4096U,4096U,false))return EINVAL;
	if(!exec->power_on||!exec->firmware_started)return EHOSTDOWN;
	if((error=adreno_read(exec,A6_GMU_POWER,&power)))return error;
	if(power&(BIT(2)|BIT(4)|BIT(6)))return EHOSTDOWN;
	if((error=adreno_read(exec,0x213U,&status)))return error;
	if(status&BIT(24))return EBUSY;
	/* Leave the fence and flush scratch intact. Only the GPU reads shader blocks. */
	uint64_t*script=(void*)((uint8_t*)mem->cpu+SNAPSHOT_SCRIPT);
	for(unsigned i=0;i<count;i++){
		uint32_t reg=regs[i],select=UINT32_MAX;
		if(reg>=0xae00U&&reg<0xaf00U)select=0x20U,reg=0xc800U+reg-0xae00U;
		else if(reg>=0xb600U&&reg<0xb700U)select=0U,reg=0xc800U+reg-0xb600U;
		if(reg>0xfffffU||used+6U>(SNAPSHOT_DATA-SNAPSHOT_SCRIPT)/8U)return E2BIG;
		if(select!=UINT32_MAX&&select!=selector){
			script[used++]=select<<8;
			script[used++]=(UINT64_C(0xd000)<<44)|BIT(21)|1U;
			selector=select;
		}
		script[used++]=mem->iova+SNAPSHOT_DATA+i*4U;
		script[used++]=((uint64_t)reg<<44)|1U;
	}
	script[used++]=0U,script[used]=0U;
	memset((uint8_t*)mem->cpu+SNAPSHOT_DATA,0,count*4U);
	adreno_barrier();
	if((error=adreno_write(exec,A6_CP_SQE_CNTL,3U))||
		(error=adreno_write64(exec,0x900U,mem->iova+SNAPSHOT_SCRIPT))||
		(error=adreno_write(exec,0x902U,1U)))return error;
	error=adreno_poll(exec,0x903U,BIT(1),BIT(1),10U);
	int stop=adreno_write(exec,0x902U,0U);
	if(error||stop)return error?:stop;
	adreno_barrier();
	memcpy(values,(uint8_t*)mem->cpu+SNAPSHOT_DATA,count*4U);
	return 0;
}

int adreno_gen6_snapshot(adreno_exec*exec,const uint32_t*regs,uint32_t*values,unsigned count){
	if(!exec||!exec->config)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&exec->ring_lock);
	int error=snapshot(exec,regs,values,count);
	spinlock_unlock_irqrestore(&exec->ring_lock,flags);
	return error;
}

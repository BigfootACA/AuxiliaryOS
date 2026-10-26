/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2019-2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022-2024 Qualcomm Innovation Center, Inc. All rights reserved.
 */

#include"qcom-qtb500.h"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<platform.h>

size_t qcom_qtb500_register_size(unsigned ports){
	if(!ports||(size_t)(ports-1U)>(SIZE_MAX-0xc18U)/16U)return 0;
	return 0xc18U+(size_t)(ports-1U)*16U;
}

void qcom_qtb500_halt(void*base,bool halt){
	uint8_t*regs=base;
	uint64_t value=mmio_read64(regs+QTB500_FENCEREQ);
	mmio_write64(regs+QTB500_FENCEREQ,halt?value|BIT(0):value&~BIT(0));
}

bool qcom_qtb500_halted(void*base){
	return !!(mmio_read64((uint8_t*)base+QTB500_FENCEACK)&BIT(0));
}

int qcom_qtb500_translate(void*base,size_t size,uint32_t sid,uint64_t iova,uint64_t*phys){
	uint8_t*regs=base;
	uint64_t start=0,ticks=0,value=0;
	bool timed=timer_is_initialized();
	int error=ETIMEDOUT;
	if(!phys)return EINVAL;
	*phys=0;
	if(!base||size<QTB500_OUTFLD0+8U||sid>UINT16_MAX)return EINVAL;
	if(timed){
		start=timer_read_tick();
		ticks=MAX((timer_read_freq()*100U+999999U)/1000000U,1U);
	}
	mmio_write64(regs+QTB500_INFLD0,sid&0x3ffU);
	/* Privileged nonsecure read, shared memory, no cache/TLB allocation. */
	mmio_write64(regs+QTB500_INFLD1,BIT(13)|(4U<<8)|BIT(3));
	mmio_write64(regs+QTB500_INFLD2,iova);
	mem_barrier();
	mmio_write64(regs+QTB500_TRIGGER,BIT(0));
	for(unsigned poll=0;;poll++){
		uint64_t status=mmio_read64(regs+QTB500_STATUS);
		value=mmio_read64(regs+QTB500_OUTFLD0);
		if(value&BIT(0)){error=EFAULT;break;}
		if(status&BIT(0)){*phys=value>>12;error=0;break;}
		if(timed&&timer_read_tick()-start>=ticks)break;
		if(!timed&&poll>=100000U)break;
		cpu_relax();
	}
	mmio_write64(regs+QTB500_TRIGGER,0);
	mem_barrier();
	if(error)log_error("QTB500 SID %#x IOVA %#llx result %#llx error %d",sid,
		(unsigned long long)iova,(unsigned long long)value,error);
	return error;
}

void qcom_qtb500_outstanding(void*base,unsigned ports){
	for(unsigned i=0;i<ports;i++)log_error("QTB500 port %u outstanding %#llx",i,
		(unsigned long long)mmio_read64((uint8_t*)base+QTB500_PORT_SNAPSHOT(i)));
}

// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea ULPI viewport transport. */

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/driver.h>
#include<kernel/usb/ulpi.h>
#include<platform.h>
#include"ci.h"

uint32_t ci_hdrc_mmio_read32(void*context,volatile void*address){
	(void)context;
	return mmio_read32((void*)address);
}

void ci_hdrc_mmio_write32(void*context,volatile void*address,uint32_t value){
	(void)context;
	mmio_write32((void*)address,value);
}

static uint32_t ci_read32(ci_hdrc*ci,volatile void*address){
	return ci->read32(ci->io_context,address);
}

static void ci_write32(ci_hdrc*ci,volatile void*address,uint32_t value){
	ci->write32(ci->io_context,address,value);
}

int ci_hdrc_map(ci_hdrc*ci){
	volatile uint8_t*op;
	uint32_t cap_length,hccparams;
	size_t available;
	if(unlikely(!ci||!ci->base||!ci->read32||!ci->write32))RET(EINVAL);
	if(ci->base_length<CI_CAP_OFFSET+8U)RET(ERANGE);
	cap_length=ci_read32(ci,ci->base+CI_CAP_OFFSET)&0xffU;
	if(cap_length<CI_OP_MIN_LENGTH)RET(EINVAL);
	available=ci->base_length-CI_CAP_OFFSET;
	if(cap_length>available||available-cap_length<CI_OP_MIN_LENGTH)RET(ERANGE);
	op=ci->base+CI_CAP_OFFSET+cap_length;
	hccparams=ci_read32(ci,ci->base+CI_CAP_OFFSET+CI_CAP_HCCPARAMS);
	ci->op=op;
	ci->op_length=available-cap_length;
	ci->lpm=(hccparams&CI_HCCPARAMS_LEN)!=0;
	return 0;
}

int ci_ulpi_wait(ci_hdrc*ci,uint32_t mask){
	if(unlikely(!ci||!ci->op))RET(EINVAL);
	for(unsigned i=0;i<CI_ULPI_POLL_COUNT;i++){
		if(!(ci_read32(ci,ci->op+CI_OP_ULPI_VIEWPORT)&mask))return 0;
		cpu_relax();
	}
	RET(ETIMEDOUT);
}

int ci_ulpi_read(ci_hdrc*ci,uint8_t address){
	uint32_t value;
	int r;
	if(unlikely(!ci||!ci->op))RET(EINVAL);
	ci_write32(ci,ci->op+CI_OP_ULPI_VIEWPORT,CI_ULPI_WRITE|CI_ULPI_WAKEUP);
	if((r=ci_ulpi_wait(ci,CI_ULPI_WAKEUP)))return r;
	ci_write32(ci,ci->op+CI_OP_ULPI_VIEWPORT,
		CI_ULPI_RUN|CI_ULPI_ADDR(address));
	if((r=ci_ulpi_wait(ci,CI_ULPI_RUN)))return r;
	value=ci_read32(ci,ci->op+CI_OP_ULPI_VIEWPORT);
	return (int)((value&CI_ULPI_DATA_MASK)>>8);
}

int ci_ulpi_write(ci_hdrc*ci,uint8_t address,uint8_t value){
	int r;
	if(unlikely(!ci||!ci->op))RET(EINVAL);
	ci_write32(ci,ci->op+CI_OP_ULPI_VIEWPORT,CI_ULPI_WRITE|CI_ULPI_WAKEUP);
	if((r=ci_ulpi_wait(ci,CI_ULPI_WAKEUP)))return r;
	ci_write32(ci,ci->op+CI_OP_ULPI_VIEWPORT,
		CI_ULPI_RUN|CI_ULPI_WRITE|CI_ULPI_ADDR(address)|CI_ULPI_DATA(value));
	return ci_ulpi_wait(ci,CI_ULPI_RUN);
}

int ci_hw_phymode_ulpi(ci_hdrc*ci){
	volatile void*reg;
	uint32_t mask,value;
	if(unlikely(!ci||!ci->op||ci->op_length<CI_OP_MIN_LENGTH))RET(EINVAL);
	if(ci->lpm){
		if(ci->op_length<CI_OP_DEVLC+4U)RET(ERANGE);
		reg=ci->op+CI_OP_DEVLC;
		mask=CI_DEVLC_PTS_MASK;
		value=CI_DEVLC_PTS_ULPI;
	}else{
		if(ci->op_length<CI_OP_PORTSC+4U)RET(ERANGE);
		reg=ci->op+CI_OP_PORTSC;
		mask=CI_PORTSC_PTS_MASK;
		value=CI_PORTSC_PTS_ULPI;
	}
	ci_write32(ci,reg,(ci_read32(ci,reg)&~mask)|value);
	return 0;
}

static int ci_ulpi_transport_read(void*context,uint8_t address){
	return ci_ulpi_read(context,address);
}

static int ci_ulpi_transport_write(void*context,uint8_t address,uint8_t value){
	return ci_ulpi_write(context,address,value);
}

static const ulpi_ops ci_ulpi_transport_ops={
	.read=ci_ulpi_transport_read,
	.write=ci_ulpi_transport_write,
};

int ci_ulpi_register(ci_hdrc*ci){
	int r;
	if(unlikely(!ci||!ci->dev||!ci->op))RET(EINVAL);
	if(ci->ulpi)RET(EEXIST);
	if((r=ci_hw_phymode_ulpi(ci)))return r;
	ci->ulpi=ulpi_register_interface(ci->dev,&ci_ulpi_transport_ops,ci);
	if(!ci->ulpi)return errno?:ENODEV;
	return 0;
}

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Common ARM GIC distributor and device-tree helpers, adapted from Linux
 * drivers/irqchip/irq-gic-common.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<platform.h>
#include"gic-common.h"

uint32_t gicd_read32(gic_common*gic,unsigned offset){
	return mmio_read32((uint8_t*)gic->dist+offset);
}

void gicd_write32(gic_common*gic,unsigned offset,uint32_t value){
	mmio_write32((uint8_t*)gic->dist+offset,value);
}

uint64_t gicd_read64(gic_common*gic,unsigned offset){
	return mmio_read64((uint8_t*)gic->dist+offset);
}

void gicd_write64(gic_common*gic,unsigned offset,uint64_t value){
	mmio_write64((uint8_t*)gic->dist+offset,value);
}

int gic_wait_rwp(gic_common*gic,unsigned timeout){
	while(gicd_read32(gic,GICD_CTLR)&GICD_CTLR_RWP){
		if(!timeout--)return ETIMEDOUT;
		mem_barrier();
	}
	return 0;
}

int gic_configure_irq(gic_common*gic,uint64_t hwirq,irq_type type){
	uint32_t value,mask;
	unsigned offset,shift;
	uintn_t flags;
	if(unlikely(!gic||!gic->dist||hwirq>=gic->lines))return EINVAL;
	if(type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_LEVEL_HIGH)return ENOTSUP;
	offset=GICD_ICFGR+(unsigned)(hwirq/16U)*4U;
	shift=(unsigned)(hwirq%16U)*2U,mask=BIT(shift+1U);
	flags=spinlock_lock_irqsave(&gic->lock);
	value=gicd_read32(gic,offset);
	if(type==IRQ_TYPE_EDGE_RISING)value|=mask;else value&=~mask;
	gicd_write32(gic,offset,value);
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return (gicd_read32(gic,offset)&mask)==(value&mask)?0:EIO;
}

void gic_dist_config(gic_common*gic,bool route_v2){
	unsigned i;
	gicd_write32(gic,GICD_CTLR,0);
	(void)gic_wait_rwp(gic,1000000);
	for(i=IRQ_SPI_BASE;i<gic->lines;i+=32){
		gicd_write32(gic,GICD_ICACTIVER+(i/32)*4,UINT32_MAX);
		gicd_write32(gic,GICD_ICENABLER+(i/32)*4,UINT32_MAX);
		gicd_write32(gic,GICD_ICPENDR+(i/32)*4,UINT32_MAX);
	}
	for(i=IRQ_SPI_BASE;i<gic->lines;i+=4)
		gicd_write32(gic,GICD_IPRIORITYR+i,0xa0a0a0a0U);
	for(i=IRQ_SPI_BASE;i<gic->lines;i+=16)
		gicd_write32(gic,GICD_ICFGR+(i/16)*4,0);
	if(route_v2)for(i=IRQ_SPI_BASE;i<gic->lines;i+=4)
		gicd_write32(gic,GICD_ITARGETSR+i,0x01010101U);
}

int gic_irq_domain_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	gic_common*gic=domain?domain->host_data:NULL;
	uint32_t kind,number,flags;
	if(unlikely(!gic||!spec||!hwirq||!type))return EINVAL;
	if(spec->param_count==1&&spec->param[0]<16){
		*hwirq=spec->param[0],*type=IRQ_TYPE_EDGE_RISING;return 0;
	}
	if(spec->param_count<3)return EINVAL;
	kind=spec->param[0],number=spec->param[1],flags=spec->param[2];
	switch(kind){
		case 0:
			if(number>987)return ERANGE;
			*hwirq=(uint64_t)number+IRQ_SPI_BASE;
			break;
		case 1:
			if(number>15)return ERANGE;
			*hwirq=(uint64_t)number+IRQ_PPI_BASE;
			break;
		case 2:
			if(gic->version<3||number>1023)return ERANGE;
			*hwirq=(uint64_t)number+GIC_ESPI_BASE;
			break;
		case 3:
			if(gic->version<3||number>63)return ERANGE;
			*hwirq=(uint64_t)number+GIC_EPPI_BASE;
			break;
		default:return EINVAL;
	}
	if(*hwirq>=domain->hwirq_max)return ERANGE;
	if(kind==0&&flags&~0xfU)return EINVAL;
	flags&=0xfU;
	if(
		flags!=IRQ_TYPE_NONE&&flags!=IRQ_TYPE_EDGE_RISING&&flags!=IRQ_TYPE_EDGE_FALLING&&
		flags!=IRQ_TYPE_EDGE_BOTH&&flags!=IRQ_TYPE_LEVEL_HIGH&&flags!=IRQ_TYPE_LEVEL_LOW
	)return EINVAL;
	*type=(irq_type)flags;
	return 0;
}

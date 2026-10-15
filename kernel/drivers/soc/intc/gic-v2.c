/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM Generic Interrupt Controller v1/v2, adapted from Linux irq-gic.c.
 */

#define TAG "gic-v2"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<platform.h>
#include"gic-common.h"

#define GICC_CTLR 0x00U
#define GICC_PMR  0x04U
#define GICC_BPR  0x08U
#define GICC_IAR  0x0cU
#define GICC_EOIR 0x10U

typedef struct gic_v2{
	gic_common common;
	void*cpuif;
	irq_chip chip;
	irq_domain*domain;
	bool cascaded;
	unsigned parent_irq;
}gic_v2;

static uint64_t gic_v2_ack(irq_chip*chip);
static uint64_t gic_v2_hwirq(irq_chip*chip,uint64_t token);

static bool gic_v2_cascade(unsigned irq,void*arg){
	gic_v2*gic=arg;
	(void)irq;
	for(unsigned i=0;i<64;i++){
		uint64_t token=gic_v2_ack(&gic->chip);
		uint64_t hwirq=gic_v2_hwirq(&gic->chip,token);
		if(hwirq==UINT64_MAX)break;
		(void)irq_dispatch_domain(gic->domain,hwirq,token);
	}
	return true;
}

static uint32_t gicc_read(gic_v2*gic,unsigned offset){
	return mmio_read32((uint8_t*)gic->cpuif+offset);
}

static void gicc_write(gic_v2*gic,unsigned offset,uint32_t value){
	mmio_write32((uint8_t*)gic->cpuif+offset,value);
}

static uint64_t gic_v2_ack(irq_chip*chip){
	gic_v2*gic=chip->data;
	return gicc_read(gic,GICC_IAR);
}

static uint64_t gic_v2_hwirq(irq_chip*chip,uint64_t token){
	(void)chip;
	return (token&0x3ffU)>=GIC_INTID_SPURIOUS?UINT64_MAX:token&0x3ffU;
}

static void gic_v2_eoi(irq_data*data,uint64_t token){
	gic_v2*gic=data->chip_data;
	if((token&0x3ffU)<GIC_INTID_SPURIOUS)gicc_write(gic,GICC_EOIR,(uint32_t)token);
}

static void gic_v2_enable(irq_data*data){
	gic_v2*gic=data->chip_data;
	if(data->hwirq<gic->common.lines)
		gicd_write32(
			&gic->common,
			GICD_ISENABLER+(unsigned)(data->hwirq/32)*4,
			BIT((unsigned)data->hwirq%32)
		);
}

static void gic_v2_disable(irq_data*data){
	gic_v2*gic=data->chip_data;
	if(data->hwirq<gic->common.lines)
		gicd_write32(
			&gic->common,
			GICD_ICENABLER+(unsigned)(data->hwirq/32)*4,
			BIT((unsigned)data->hwirq%32)
		);
}

static int gic_v2_get_state(irq_data*data,irqchip_irq_state which,bool*state){
	gic_v2*gic=data->chip_data;
	if(which!=IRQCHIP_STATE_MASKED)return ENOTSUP;
	if(data->hwirq>=gic->common.lines)return EINVAL;
	uint32_t enabled=gicd_read32(&gic->common,GICD_ISENABLER+(unsigned)(data->hwirq/32)*4);
	*state=!(enabled&BIT((unsigned)data->hwirq%32));
	return 0;
}

static int gic_v2_set_state(irq_data*data,irqchip_irq_state which,bool state){
	if(which!=IRQCHIP_STATE_MASKED)return ENOTSUP;
	if(state)gic_v2_disable(data);else gic_v2_enable(data);
	mem_barrier();
	bool masked;
	int result=gic_v2_get_state(data,which,&masked);
	if(result)return result;
	return masked==state?0:EIO;
}

static int gic_v2_set_type(irq_data*data,irq_type type){
	gic_v2*gic=data->chip_data;
	int r;
	if(data->hwirq<16)
		return type==IRQ_TYPE_EDGE_RISING?0:EINVAL;
	r=gic_configure_irq(&gic->common,data->hwirq,type);
	/* PPI configuration is commonly fixed by firmware or the GIC itself. */
	return r&&data->hwirq<IRQ_SPI_BASE?0:r;
}

static int gic_v2_set_affinity(irq_data*data,uint64_t cpu_mask){
	gic_v2*gic=data->chip_data;
	uint32_t value;
	unsigned offset,shift;
	uintn_t flags;
	if(data->hwirq<IRQ_SPI_BASE||data->hwirq>=gic->common.lines)return EINVAL;
	if(!cpu_mask||(cpu_mask&~0xffULL))return ERANGE;
	offset=GICD_ITARGETSR+(unsigned)(data->hwirq&~3ULL);
	shift=(unsigned)(data->hwirq&3ULL)*8;
	flags=spinlock_lock_irqsave(&gic->common.lock);
	value=gicd_read32(&gic->common,offset);
	value=(value&~(0xffU<<shift))|((uint32_t)cpu_mask<<shift);
	gicd_write32(&gic->common,offset,value);
	spinlock_unlock_irqrestore(&gic->common.lock,flags);
	return 0;
}

static int gic_v2_send_ipi(irq_chip*chip,unsigned sgi,uint64_t cpu_mask){
	gic_v2*gic=chip->data;
	if(sgi>=16||!cpu_mask||(cpu_mask&~0xffULL))return EINVAL;
	mem_barrier();
	gicd_write32(&gic->common,GICD_SGIR,((uint32_t)cpu_mask<<16)|sgi);
	mem_barrier();
	return 0;
}

static void gic_v2_init_cpu(irq_chip*chip){
	gic_v2*gic=chip->data;
	unsigned i;
	gicd_write32(&gic->common,GICD_ICENABLER,UINT32_MAX);
	gicd_write32(&gic->common,GICD_ICACTIVER,UINT32_MAX);
	gicd_write32(&gic->common,GICD_ICPENDR,UINT32_MAX);
	for(i=0;i<IRQ_SPI_BASE;i+=4)
		gicd_write32(&gic->common,GICD_IPRIORITYR+i,0xa0a0a0a0U);
	gicc_write(gic,GICC_PMR,GIC_PRIORITY_MASK);
	gicc_write(gic,GICC_BPR,0);
	gicc_write(gic,GICC_CTLR,1);
	mem_barrier();
}

static int gic_v2_domain_map(irq_domain*domain,irq_data*data){
	gic_v2*gic=domain->host_data;
	if(data->hwirq>=gic->common.lines)return ERANGE;
	data->chip=&gic->chip,data->chip_data=gic;
	if(data->hwirq<IRQ_SPI_BASE)data->flags|=IRQ_DATA_PER_CPU;
	return 0;
}

static const irq_domain_ops gic_v2_domain_ops={
	.translate=gic_irq_domain_translate,
	.map=gic_v2_domain_map,
};

static int gic_v2_probe(device*dev){
	gic_v2*gic;
	device_mem*dist,*cpuif;
	int r;
	unsigned parent_irq=IRQ_SPURIOUS;
	irq_data*parent_data;
	irq_domain*parent_domain=NULL;
	if(unlikely(!dev||!(gic=dev->data)))return EINVAL;
	dist=dev->res;
	if(unlikely(!dist||!(cpuif=dist->next)))return EINVAL;
	if(dist->length<0x1000||cpuif->length<0x100)return ERANGE;
	gic->common.dist=(void*)(uintn_t)dist->base;
	gic->common.version=2;
	spinlock_init(&gic->common.lock);
	gic->cpuif=(void*)(uintn_t)cpuif->base;
	gic->common.lines=((gicd_read32(&gic->common,GICD_TYPER)&0x1fU)+1U)*32U;
	gic->common.lines=MIN(gic->common.lines,GIC_INTID_SPURIOUS);
	gic->chip=(irq_chip){
		.name="gic-v2",
		.data=gic,
		.ack=gic_v2_ack,
		.irq_to_hwirq=gic_v2_hwirq,
		.eoi=gic_v2_eoi,
		.enable=gic_v2_enable,
		.disable=gic_v2_disable,
		.get_state=gic_v2_get_state,
		.set_state=gic_v2_set_state,
		.set_type=gic_v2_set_type,
		.set_affinity=gic_v2_set_affinity,
		.send_ipi=gic_v2_send_ipi,
		.init_cpu=gic_v2_init_cpu,
	};
	if(of_irq_get(&dev->of,0,&parent_irq,NULL)==0&&parent_irq<IRQ_COUNT){
		parent_data=irq_get_data(parent_irq);
		if(parent_data){
			parent_domain=parent_data->domain;
			gic->cascaded=true;
			gic->parent_irq=parent_irq;
		}
	}
	gic->domain=irq_domain_create(
		"gic-v2",of_node_get_fdt(&dev->of),dev->of.node,
		gic->common.lines,&gic->chip,
		&gic_v2_domain_ops,gic,parent_domain,IRQ_DOMAIN_IDENTITY
	);
	if(!gic->domain)return errno?:ENOMEM;
	gic_dist_config(&gic->common,true);
	gicd_write32(&gic->common,GICD_CTLR,1);
	if((r=gic_wait_rwp(&gic->common,1000000))!=0)goto fail_domain;
	if((r=irq_domain_create_mappings(gic->domain,0,gic->common.lines))!=0)
		goto fail_domain;
	if(gic->cascaded){
		if((r=irq_register(gic->parent_irq,gic_v2_cascade,gic,"gic-v2-cascade"))!=0)
			goto fail_mappings;
		irq_enable(gic->parent_irq);
		gic_v2_init_cpu(&gic->chip);
	}else{
		if((r=irq_set_primary_domain(gic->domain))!=0)goto fail_mappings;
		irq_init_cpu();
	}
	dev_info(dev,"GICv2 with %u lines, dist 0x%"FMT_HN" cpu 0x%"FMT_HN,gic->common.lines,(uintn_t)dist->base,(uintn_t)cpuif->base);
	return 0;

fail_mappings:
	(void)irq_domain_dispose_mappings(gic->domain);
fail_domain:
	(void)irq_domain_remove(gic->domain);
	gic->domain=NULL;
	return r;
}

static const char gic_v2_name[]="ARM GICv2";
static const of_match gic_v2_of_match[]={
	{"arm,gic-400",gic_v2_name},
	{"arm,arm11mp-gic",gic_v2_name},
	{"arm,arm1176jzf-devchip-gic",gic_v2_name},
	{"arm,cortex-a15-gic",gic_v2_name},
	{"arm,cortex-a9-gic",gic_v2_name},
	{"arm,cortex-a7-gic",gic_v2_name},
	{"qcom,msm-8660-qgic",gic_v2_name},
	{"qcom,msm-qgic2",gic_v2_name},
	{"arm,pl390",gic_v2_name},
	{"arm,tc11mp-gic",gic_v2_name},
	{"arm,eb11mp-gic",gic_v2_name},
	{NULL,NULL},
};

static driver gic_v2_driver={
	.id="arm-gic-v2",
	.name="ARM Generic Interrupt Controller v2",
	.type=DRIVER_INTC,
	.data_size=sizeof(gic_v2),
	.probe=gic_v2_probe,
	.of=(of_match*)gic_v2_of_match,
	.features={
		.mmio=true,
		.early=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(gic_v2_driver);

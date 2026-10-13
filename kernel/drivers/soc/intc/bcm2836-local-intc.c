/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * BCM2836 local interrupt controller, adapted from Linux irq-bcm2836.c.
 */

#define TAG "bcm2836-local-intc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<platform.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>

#define BCM2836_LOCAL_CONTROL             0x000U
#define BCM2836_LOCAL_PRESCALER           0x008U
#define BCM2836_LOCAL_PM_ROUTING_SET      0x010U
#define BCM2836_LOCAL_PM_ROUTING_CLEAR    0x014U
#define BCM2836_LOCAL_TIMER_CONTROL       0x040U
#define BCM2836_LOCAL_MAILBOX_CONTROL     0x050U
#define BCM2836_LOCAL_IRQ_PENDING         0x060U
#define BCM2836_LOCAL_MAILBOX0_SET        0x080U
#define BCM2836_LOCAL_MAILBOX0_CLEAR      0x0c0U
#define BCM2836_LOCAL_CPU_STRIDE          4U
#define BCM2836_LOCAL_MAILBOX_CPU_STRIDE  16U
#define BCM2836_LOCAL_IRQ_COUNT           10U
#define BCM2836_LOCAL_TIMER_FIRST         0U
#define BCM2836_LOCAL_TIMER_LAST          3U
#define BCM2836_LOCAL_MAILBOX_FIRST       4U
#define BCM2836_LOCAL_MAILBOX_LAST        7U
#define BCM2836_LOCAL_GPU_IRQ             8U
#define BCM2836_LOCAL_PMU_IRQ             9U

typedef struct bcm2836_local_intc{
	device*dev;
	uint8_t*base;
	spinlock lock;
	irq_chip chip;
	irq_domain*domain;
}bcm2836_local_intc;

static inline uint32_t bcm2836_local_read(bcm2836_local_intc*intc,unsigned offset){
	return mmio_read32(intc->base+offset);
}

static inline void bcm2836_local_write(bcm2836_local_intc*intc,unsigned offset,uint32_t value){
	mmio_write32(intc->base+offset,value);
}

static unsigned bcm2836_local_cpu(void){
	cpu*current=cpu_get_current();
	return current?(unsigned)current->index:0;
}

static uint64_t bcm2836_local_ack(irq_chip*chip){
	bcm2836_local_intc*intc=chip?chip->data:NULL;
	unsigned cpu_id,bit;
	uint32_t mailbox,pending;
	if(unlikely(!intc))return UINT64_MAX;
	cpu_id=bcm2836_local_cpu();
	pending=bcm2836_local_read(intc,BCM2836_LOCAL_IRQ_PENDING+BCM2836_LOCAL_CPU_STRIDE*cpu_id);
	if(!pending)return UINT64_MAX;
	bit=(unsigned)__builtin_ctz(pending);
	if(bit!=BCM2836_LOCAL_MAILBOX_FIRST)return bit<BCM2836_LOCAL_IRQ_COUNT?bit:UINT64_MAX;
	mailbox=bcm2836_local_read(
		intc,BCM2836_LOCAL_MAILBOX0_CLEAR+BCM2836_LOCAL_MAILBOX_CPU_STRIDE*cpu_id
	);
	if(!mailbox)return BCM2836_LOCAL_MAILBOX_FIRST;
	bit=(unsigned)__builtin_ctz(mailbox);
	bcm2836_local_write(
		intc,BCM2836_LOCAL_MAILBOX0_CLEAR+BCM2836_LOCAL_MAILBOX_CPU_STRIDE*cpu_id,BIT(bit)
	);
	return bit;
}

static uint64_t bcm2836_local_hwirq(irq_chip*chip,uint64_t token){
	(void)chip;
	return token<BCM2836_LOCAL_IRQ_COUNT?token:UINT64_MAX;
}

static void bcm2836_local_update(bcm2836_local_intc*intc,unsigned offset,unsigned bit,bool enable){
	uint32_t value;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&intc->lock);
	value=bcm2836_local_read(intc,offset);
	if(enable)value|=BIT(bit);else value&=~BIT(bit);
	bcm2836_local_write(intc,offset,value);
	spinlock_unlock_irqrestore(&intc->lock,flags);
}

static void bcm2836_local_set_enabled(irq_data*data,bool enable){
	bcm2836_local_intc*intc=data?data->chip_data:NULL;
	unsigned cpu_id,hwirq;
	if(unlikely(!intc||data->hwirq>=BCM2836_LOCAL_IRQ_COUNT))return;
	cpu_id=bcm2836_local_cpu(),hwirq=(unsigned)data->hwirq;
	if(hwirq>=BCM2836_LOCAL_TIMER_FIRST&&hwirq<=BCM2836_LOCAL_TIMER_LAST){
		bcm2836_local_update(
			intc,BCM2836_LOCAL_TIMER_CONTROL+BCM2836_LOCAL_CPU_STRIDE*cpu_id,
			hwirq-BCM2836_LOCAL_TIMER_FIRST,enable
		);
		return;
	}
	if(hwirq>=BCM2836_LOCAL_MAILBOX_FIRST&&hwirq<=BCM2836_LOCAL_MAILBOX_LAST){
		bcm2836_local_update(
			intc,BCM2836_LOCAL_MAILBOX_CONTROL+BCM2836_LOCAL_CPU_STRIDE*cpu_id,
			hwirq-BCM2836_LOCAL_MAILBOX_FIRST,enable
		);
		return;
	}
	if(hwirq==BCM2836_LOCAL_PMU_IRQ)bcm2836_local_write(
		intc,enable?BCM2836_LOCAL_PM_ROUTING_SET:BCM2836_LOCAL_PM_ROUTING_CLEAR,BIT(cpu_id)
	);
}

static void bcm2836_local_enable(irq_data*data){
	bcm2836_local_set_enabled(data,true);
}

static void bcm2836_local_disable(irq_data*data){
	bcm2836_local_set_enabled(data,false);
}

static int bcm2836_local_set_type(irq_data*data,irq_type type){
	(void)data;
	return type==IRQ_TYPE_NONE||type==IRQ_TYPE_LEVEL_HIGH?0:ENOTSUP;
}

static int bcm2836_local_send_ipi(irq_chip*chip,unsigned sgi,uint64_t cpu_mask){
	bcm2836_local_intc*intc=chip?chip->data:NULL;
	if(unlikely(!intc||sgi>=32||!cpu_mask))return EINVAL;
	mem_barrier();
	for(unsigned cpu_id=0;cpu_id<64;cpu_id++)if(cpu_mask&BIT(cpu_id))
		bcm2836_local_write(
			intc,BCM2836_LOCAL_MAILBOX0_SET+BCM2836_LOCAL_MAILBOX_CPU_STRIDE*cpu_id,BIT(sgi)
		);
	mem_barrier();
	return 0;
}

static void bcm2836_local_init_cpu(irq_chip*chip){
	bcm2836_local_intc*intc=chip?chip->data:NULL;
	unsigned cpu_id;
	if(unlikely(!intc))return;
	cpu_id=bcm2836_local_cpu();
	bcm2836_local_write(intc,BCM2836_LOCAL_TIMER_CONTROL+BCM2836_LOCAL_CPU_STRIDE*cpu_id,0);
	bcm2836_local_write(intc,BCM2836_LOCAL_MAILBOX_CONTROL+BCM2836_LOCAL_CPU_STRIDE*cpu_id,BIT(0));
}

static int bcm2836_local_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	uint32_t parsed;
	(void)domain;
	if(unlikely(!spec||!hwirq||!type||(spec->param_count!=1&&spec->param_count!=2)))return EINVAL;
	if(spec->param[0]>=BCM2836_LOCAL_IRQ_COUNT)return ERANGE;
	parsed=spec->param_count==2?spec->param[1]&0xfU:IRQ_TYPE_NONE;
	if(parsed!=IRQ_TYPE_NONE&&parsed!=IRQ_TYPE_LEVEL_HIGH)return EINVAL;
	*hwirq=spec->param[0],*type=(irq_type)parsed;
	return 0;
}

static int bcm2836_local_map(irq_domain*domain,irq_data*data){
	bcm2836_local_intc*intc=domain?domain->host_data:NULL;
	if(unlikely(!intc||!data||data->hwirq>=BCM2836_LOCAL_IRQ_COUNT))return EINVAL;
	data->chip=&intc->chip,data->chip_data=intc,data->flags|=IRQ_DATA_PER_CPU;
	return 0;
}

static const irq_domain_ops bcm2836_local_domain_ops={
	.translate=bcm2836_local_translate,
	.map=bcm2836_local_map,
};

static int bcm2836_local_probe(device*dev){
	bcm2836_local_intc*intc;
	fdt tree;
	int r;
	if(unlikely(!dev||!(intc=dev->data)||!dev->res||dev->res->length<0x100U))return ENODEV;
	tree=of_node_get_fdt(&dev->of);
	/* BCM2711 retains this register block, but routes interrupts through GICv2. */
	if(!fdt_getprop(tree,dev->of.node,"interrupt-controller",NULL))return ENODEV;
	intc->dev=dev,intc->base=(uint8_t*)(uintptr_t)dev->res->base;
	spinlock_init(&intc->lock);
	intc->chip=(irq_chip){
		.name="bcm2836-local-intc",
		.data=intc,
		.ack=bcm2836_local_ack,
		.irq_to_hwirq=bcm2836_local_hwirq,
		.enable=bcm2836_local_enable,
		.disable=bcm2836_local_disable,
		.set_type=bcm2836_local_set_type,
		.send_ipi=bcm2836_local_send_ipi,
		.init_cpu=bcm2836_local_init_cpu,
	};
	intc->domain=irq_domain_create(
		"bcm2836-local-intc",tree,dev->of.node,
		BCM2836_LOCAL_IRQ_COUNT,&intc->chip,&bcm2836_local_domain_ops,intc,NULL,IRQ_DOMAIN_IDENTITY
	);
	if(!intc->domain)return errno?:ENOMEM;
	bcm2836_local_write(intc,BCM2836_LOCAL_CONTROL,0);
	bcm2836_local_write(intc,BCM2836_LOCAL_PRESCALER,0x80000000U);
	if((r=irq_domain_create_mappings(intc->domain,0,BCM2836_LOCAL_IRQ_COUNT))!=0)goto fail_domain;
	if((r=irq_set_primary_domain(intc->domain))!=0)goto fail_mappings;
	irq_init_cpu();
	dev_info(dev,"BCM2836 local interrupt controller with %u lines",BCM2836_LOCAL_IRQ_COUNT);
	return 0;

fail_mappings:
	(void)irq_domain_dispose_mappings(intc->domain);
fail_domain:
	(void)irq_domain_remove(intc->domain),intc->domain=NULL;
	return r;
}

static const of_match bcm2836_local_of_match[]={
	{"brcm,bcm2836-l1-intc",NULL},
	{NULL,NULL},
};

static driver bcm2836_local_driver={
	.id="bcm2836-local-intc",
	.name="Broadcom BCM2836 local interrupt controller",
	.type=DRIVER_INTC,
	.data_size=sizeof(bcm2836_local_intc),
	.probe=bcm2836_local_probe,
	.of=(of_match*)bcm2836_local_of_match,
	.features={
		.mmio=true,
		.early=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(bcm2836_local_driver);

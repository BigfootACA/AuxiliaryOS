/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Allwinner A10 and suniv interrupt controller, adapted from Linux irq-sun4i.
 */

#define TAG "sun4i-intc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>

#define SUN4I_IRQ_LINES             96U
#define SUN4I_IRQ_BANKS             3U
#define SUN4I_IRQ_VECTOR            0x00U
#define SUN4I_IRQ_PROTECTION        0x08U
#define SUN4I_IRQ_NMI_CTRL          0x0cU
#define SUN4I_IRQ_PENDING(_bank)    (0x10U+(_bank)*4U)
#define SUN4I_IRQ_ENABLE(_d,_bank)  ((_d)->variant->enable_offset+(_bank)*4U)
#define SUN4I_IRQ_MASK(_d,_bank)    ((_d)->variant->mask_offset+(_bank)*4U)

typedef struct sun4i_intc_variant{
	uint8_t enable_offset;
	uint8_t mask_offset;
}sun4i_intc_variant;

typedef struct sun4i_intc{
	device*dev;
	uint8_t*base;
	const sun4i_intc_variant*variant;
	spinlock lock;
	irq_chip chip;
	irq_domain*domain;
}sun4i_intc;

static inline uint32_t sun4i_intc_read(sun4i_intc*intc,unsigned offset){
	return mmio_read32(intc->base+offset);
}

static inline void sun4i_intc_write(
	sun4i_intc*intc,unsigned offset,uint32_t value
){
	mmio_write32(intc->base+offset,value);
}

static uint64_t sun4i_intc_ack(irq_chip*chip){
	sun4i_intc*intc=chip?chip->data:NULL;
	uint32_t vector;
	if(unlikely(!intc))return UINT64_MAX;
	vector=sun4i_intc_read(intc,SUN4I_IRQ_VECTOR);
	if(vector==0&&!(sun4i_intc_read(intc,SUN4I_IRQ_PENDING(0))&BIT(0)))
		return UINT64_MAX;
	return vector;
}

static uint64_t sun4i_intc_hwirq(irq_chip*chip,uint64_t token){
	uint64_t hwirq;
	(void)chip;
	if(token==UINT64_MAX)return UINT64_MAX;
	hwirq=token>>2;
	return hwirq<SUN4I_IRQ_LINES?hwirq:UINT64_MAX;
}

static void sun4i_intc_eoi(irq_data*data,uint64_t token){
	sun4i_intc*intc=data?data->chip_data:NULL;
	(void)token;
	/* Only interrupt zero, the external NMI, is acknowledged here. */
	if(intc&&data->hwirq==0)
		sun4i_intc_write(intc,SUN4I_IRQ_PENDING(0),BIT(0));
}

static void sun4i_intc_set_enabled(irq_data*data,bool enabled){
	sun4i_intc*intc=data?data->chip_data:NULL;
	unsigned bank,bit,offset;
	uint32_t value;
	uintn_t flags;
	if(unlikely(!intc||data->hwirq>=SUN4I_IRQ_LINES))return;
	bank=(unsigned)data->hwirq/32U,bit=(unsigned)data->hwirq%32U;
	offset=SUN4I_IRQ_ENABLE(intc,bank);
	flags=spinlock_lock_irqsave(&intc->lock);
	value=sun4i_intc_read(intc,offset);
	if(enabled)value|=BIT(bit);else value&=~BIT(bit);
	sun4i_intc_write(intc,offset,value);
	spinlock_unlock_irqrestore(&intc->lock,flags);
}

static void sun4i_intc_enable(irq_data*data){
	sun4i_intc_set_enabled(data,true);
}

static void sun4i_intc_disable(irq_data*data){
	sun4i_intc_set_enabled(data,false);
}

static int sun4i_intc_map(irq_domain*domain,irq_data*data){
	sun4i_intc*intc=domain?domain->host_data:NULL;
	if(unlikely(!intc||!data||data->hwirq>=SUN4I_IRQ_LINES))return EINVAL;
	data->chip=&intc->chip,data->chip_data=intc;
	return 0;
}

static const irq_domain_ops sun4i_intc_domain_ops={
	.map=sun4i_intc_map,
};

static int sun4i_intc_probe(device*dev){
	sun4i_intc*intc;
	int r;
	if(unlikely(!dev||!(intc=dev->data)||!dev->res||dev->res->next||dev->res->length<0x5cU))return ENODEV;
	if(unlikely(!dev->of.match))return EINVAL;
	intc->variant=dev->of.match->data;
	if(unlikely(!intc->variant))return EINVAL;
	intc->dev=dev,intc->base=(uint8_t*)(uintn_t)dev->res->base;
	spinlock_init(&intc->lock);
	intc->chip=(irq_chip){
		.name="sun4i-intc",
		.data=intc,
		.ack=sun4i_intc_ack,
		.irq_to_hwirq=sun4i_intc_hwirq,
		.eoi=sun4i_intc_eoi,
		.enable=sun4i_intc_enable,
		.disable=sun4i_intc_disable,
	};
	intc->domain=irq_domain_create(
		"sun4i-intc",of_node_get_fdt(&dev->of),dev->of.node,
		SUN4I_IRQ_LINES,&intc->chip,&sun4i_intc_domain_ops,intc,NULL,
		IRQ_DOMAIN_IDENTITY
	);
	if(!intc->domain)return errno?:ENOMEM;
	for(unsigned bank=0;bank<SUN4I_IRQ_BANKS;bank++){
		sun4i_intc_write(intc,SUN4I_IRQ_ENABLE(intc,bank),0);
		sun4i_intc_write(intc,SUN4I_IRQ_MASK(intc,bank),0);
		sun4i_intc_write(intc,SUN4I_IRQ_PENDING(bank),UINT32_MAX);
	}
	sun4i_intc_write(intc,SUN4I_IRQ_PROTECTION,1);
	sun4i_intc_write(intc,SUN4I_IRQ_NMI_CTRL,0);
	if((r=irq_domain_create_mappings(intc->domain,0,SUN4I_IRQ_LINES))!=0)
		goto fail_domain;
	if((r=irq_set_primary_domain(intc->domain))!=0)goto fail_mappings;
	dev_info(dev,"Allwinner interrupt controller with %u lines at 0x%"FMT_H64,SUN4I_IRQ_LINES,dev->res->real);
	return 0;

fail_mappings:
	(void)irq_domain_dispose_mappings(intc->domain);
fail_domain:
	(void)irq_domain_remove(intc->domain);
	intc->domain=NULL;
	return r;
}

static const sun4i_intc_variant sun4i_intc_variant_data={
	.enable_offset=0x40U,
	.mask_offset=0x50U,
};
static const sun4i_intc_variant suniv_intc_variant_data={
	.enable_offset=0x20U,
	.mask_offset=0x30U,
};

static const of_match sun4i_intc_matches[]={
	{"allwinner,sun4i-a10-ic",&sun4i_intc_variant_data},
	{"allwinner,suniv-f1c100s-ic",&suniv_intc_variant_data},
	{NULL,NULL},
};

static driver sun4i_intc_driver={
	.id="sun4i-intc",
	.name="Allwinner A10 interrupt controller",
	.type=DRIVER_INTC,
	.data_size=sizeof(sun4i_intc),
	.probe=sun4i_intc_probe,
	.of=(of_match*)sun4i_intc_matches,
	.features={
		.mmio=true,
		.early=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(sun4i_intc_driver);

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Allwinner A31/H6 R_INTC wakeup interrupt controller, adapted from Linux
 * irq-sun6i-r.c.
 */

#define TAG "sun6i-r-intc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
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

#define SUN6I_NMI_CTRL             0x0cU
#define SUN6I_IRQ_PENDING(_n)      (0x10U+4U*(_n))
#define SUN6I_IRQ_ENABLE(_n)       (0x40U+4U*(_n))
#define SUN6I_MUX_ENABLE(_n)       (0xc0U+4U*(_n))
#define SUN6I_NMI_BIT              BIT(0)
#define SUN6I_NR_TOP_LEVEL_IRQS    64U
#define SUN6I_NR_MUX_BITS          128U
#define SUN6I_REQUIRED_SIZE        0xd0U

enum sun6i_nmi_source_type{
	SUN6I_NMI_LEVEL_LOW,
	SUN6I_NMI_EDGE_FALLING,
	SUN6I_NMI_LEVEL_HIGH,
	SUN6I_NMI_EDGE_RISING,
};

typedef struct sun6i_r_intc_variant{
	uint8_t first_mux_irq;
	uint8_t nr_mux_irqs;
	uint32_t mux_valid[4];
}sun6i_r_intc_variant;

typedef struct sun6i_r_intc{
	device*dev;
	uint8_t*base;
	const sun6i_r_intc_variant*variant;
	spinlock lock;
	irq_chip chip;
	irq_domain*domain;
	irq_domain*parent_domain;
	uint32_t nmi_hwirq;
}sun6i_r_intc;

static inline uint32_t sun6i_r_read(sun6i_r_intc*intc,unsigned offset){
	return mmio_read32(intc->base+offset);
}

static inline void sun6i_r_write(
	sun6i_r_intc*intc,unsigned offset,uint32_t value
){
	mmio_write32(intc->base+offset,value);
}

static void sun6i_r_parent_enable(irq_data*data){
	sun6i_r_intc*intc=data?data->chip_data:NULL;
	irq_data*parent=data?data->parent_data:NULL;
	if(intc&&data->hwirq==intc->nmi_hwirq)
		sun6i_r_write(intc,SUN6I_IRQ_PENDING(0),SUN6I_NMI_BIT);
	if(parent&&parent->chip&&parent->chip->enable)
		parent->chip->enable(parent);
}

static void sun6i_r_parent_disable(irq_data*data){
	irq_data*parent=data?data->parent_data:NULL;
	if(parent&&parent->chip&&parent->chip->disable)
		parent->chip->disable(parent);
}

static void sun6i_r_eoi(irq_data*data,uint64_t token){
	sun6i_r_intc*intc=data?data->chip_data:NULL;
	irq_data*parent=data?data->parent_data:NULL;
	if(intc&&data->hwirq==intc->nmi_hwirq)
		sun6i_r_write(intc,SUN6I_IRQ_PENDING(0),SUN6I_NMI_BIT);
	if(parent&&parent->chip&&parent->chip->eoi)
		parent->chip->eoi(parent,token);
}

static int sun6i_r_parent_type(irq_data*data,irq_type type){
	irq_data*parent=data?data->parent_data:NULL;
	int r;
	if(!parent||!parent->chip||!parent->chip->set_type)return ENOTSUP;
	r=parent->chip->set_type(parent,type);
	if(!r)parent->type=type;
	return r;
}

static int sun6i_r_set_type(irq_data*data,irq_type type){
	sun6i_r_intc*intc=data?data->chip_data:NULL;
	uint32_t source;
	uintn_t flags;
	if(unlikely(!intc||data->hwirq>=SUN6I_NR_MUX_BITS))return EINVAL;
	if(data->hwirq!=intc->nmi_hwirq)return sun6i_r_parent_type(data,type);
	switch(type){
		case IRQ_TYPE_EDGE_RISING:source=SUN6I_NMI_EDGE_RISING;break;
		case IRQ_TYPE_EDGE_FALLING:source=SUN6I_NMI_EDGE_FALLING;break;
		case IRQ_TYPE_LEVEL_HIGH:source=SUN6I_NMI_LEVEL_HIGH;break;
		case IRQ_TYPE_LEVEL_LOW:source=SUN6I_NMI_LEVEL_LOW;break;
		default:return EINVAL;
	}
	flags=spinlock_lock_irqsave(&intc->lock);
	sun6i_r_write(intc,SUN6I_NMI_CTRL,source);
	spinlock_unlock_irqrestore(&intc->lock,flags);
	/* The GIC sees the output of an internal latch, always level high. */
	return sun6i_r_parent_type(data,IRQ_TYPE_LEVEL_HIGH);
}

static int sun6i_r_affinity(irq_data*data,uint64_t cpu_mask){
	irq_data*parent=data?data->parent_data:NULL;
	if(!parent||!parent->chip||!parent->chip->set_affinity)return ENOTSUP;
	return parent->chip->set_affinity(parent,cpu_mask);
}

static bool sun6i_r_valid_type(uint32_t type){
	return type==IRQ_TYPE_NONE||type==IRQ_TYPE_EDGE_RISING||
		type==IRQ_TYPE_EDGE_FALLING||type==IRQ_TYPE_EDGE_BOTH||
		type==IRQ_TYPE_LEVEL_HIGH||type==IRQ_TYPE_LEVEL_LOW;
}

static int sun6i_r_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	sun6i_r_intc*intc=domain?domain->host_data:NULL;
	uint32_t parsed;
	if(unlikely(!intc||!spec||!hwirq||!type))return EINVAL;
	/* Preserve the deprecated two-cell NMI-only binding. */
	if(spec->param_count==2&&spec->param[0]==0){
		parsed=spec->param[1]&0xfU;
		if(!sun6i_r_valid_type(parsed))return EINVAL;
		*hwirq=intc->nmi_hwirq,*type=(irq_type)parsed;
		return 0;
	}
	/* The current binding has the same cell layout as a GIC SPI. */
	if(spec->param_count<3||spec->param[0]!=0||spec->param[1]>=SUN6I_NR_MUX_BITS)return EINVAL;
	parsed=spec->param[2]&0xfU;
	if(!sun6i_r_valid_type(parsed))return EINVAL;
	*hwirq=spec->param[1],*type=(irq_type)parsed;
	return 0;
}

static int sun6i_r_map(irq_domain*domain,irq_data*data){
	sun6i_r_intc*intc=domain?domain->host_data:NULL;
	irq_fwspec spec;
	irq_type parent_type,parent_parsed;
	uint64_t parent_hwirq;
	unsigned parent_irq;
	int r;
	if(unlikely(!intc||!data||data->hwirq>=SUN6I_NR_MUX_BITS))return ERANGE;
	parent_type=data->hwirq==intc->nmi_hwirq?
		IRQ_TYPE_LEVEL_HIGH:data->type;
	spec=(irq_fwspec){
		.fdt=intc->parent_domain->fdt,
		.node=intc->parent_domain->node,
		.param_count=3,
		.param={0,(uint32_t)data->hwirq,(uint32_t)parent_type},
	};
	if((r=irq_domain_translate(intc->parent_domain,&spec,&parent_hwirq,&parent_parsed))!=0)return r;
	parent_irq=irq_find_mapping(intc->parent_domain,parent_hwirq);
	/* GIC domains pre-map all standard SPIs.  Do not allocate a parent here:
	* this IRQ core cannot safely dispose a parent from a child's unmap hook. */
	if(parent_irq==IRQ_SPURIOUS)return EPROBE_DEFER;
	if(!(data->parent_data=irq_get_data(parent_irq)))return EPROBE_DEFER;
	data->chip=&intc->chip,data->chip_data=intc;
	if(data->type!=IRQ_TYPE_NONE)return sun6i_r_set_type(data,data->type);
	return 0;
}

static const irq_domain_ops sun6i_r_domain_ops={
	.translate=sun6i_r_translate,
	.map=sun6i_r_map,
};

static void sun6i_r_hw_disable(sun6i_r_intc*intc){
	for(unsigned bank=0;bank<SUN6I_NR_TOP_LEVEL_IRQS/32U;bank++)
		sun6i_r_write(intc,SUN6I_IRQ_ENABLE(bank),0);
	for(unsigned bank=0;bank<SUN6I_NR_MUX_BITS/32U;bank++)
		sun6i_r_write(intc,SUN6I_MUX_ENABLE(bank),0);
}

static int sun6i_r_probe(device*dev){
	sun6i_r_intc*intc;
	irq_data*parent_data;
	irq_type parent_type;
	unsigned nmi_irq;
	int r;
	if(unlikely(!dev||!(intc=dev->data)||!dev->res||dev->res->length<SUN6I_REQUIRED_SIZE||!dev->of.match))return ENODEV;
	intc->variant=dev->of.match->data;
	if(unlikely(!intc->variant))return ENODEV;
	intc->dev=dev,intc->base=(uint8_t*)(uintn_t)dev->res->base;
	spinlock_init(&intc->lock);
	if((r=of_irq_get(&dev->of,0,&nmi_irq,&parent_type))!=0)return r;
	if(!(parent_data=irq_get_data(nmi_irq))||!parent_data->domain)
		return EPROBE_DEFER;
	if(parent_data->hwirq<IRQ_SPI_BASE||parent_type!=IRQ_TYPE_LEVEL_HIGH)
		return EINVAL;
	intc->nmi_hwirq=(uint32_t)(parent_data->hwirq-IRQ_SPI_BASE);
	if(intc->nmi_hwirq>=SUN6I_NR_MUX_BITS)return ERANGE;
	intc->parent_domain=parent_data->domain;
	intc->chip=(irq_chip){
		.name="sun6i-r-intc",
		.data=intc,
		.enable=sun6i_r_parent_enable,
		.disable=sun6i_r_parent_disable,
		.eoi=sun6i_r_eoi,
		.set_type=sun6i_r_set_type,
		.set_affinity=sun6i_r_affinity,
	};
	intc->domain=irq_domain_create(
		"sun6i-r-intc",of_node_get_fdt(&dev->of),dev->of.node,SUN6I_NR_MUX_BITS,
		&intc->chip,&sun6i_r_domain_ops,intc,intc->parent_domain,0
	);
	if(!intc->domain)return errno?:ENOMEM;
	sun6i_r_hw_disable(intc);
	sun6i_r_write(intc,SUN6I_IRQ_PENDING(0),SUN6I_NMI_BIT);
	/* Only the NMI path is required while the system is running. */
	sun6i_r_write(intc,SUN6I_IRQ_ENABLE(0),SUN6I_NMI_BIT);
	dev_info(
		dev,"Allwinner R_INTC, NMI SPI %u, wake mux %u..%u",
		intc->nmi_hwirq,intc->variant->first_mux_irq,(unsigned)intc->variant->first_mux_irq+intc->variant->nr_mux_irqs-1U
	);
	return 0;
}

static int sun6i_r_remove(device*dev){
	sun6i_r_intc*intc=dev?dev->data:NULL;
	int r;
	if(!intc)return 0;
	if(intc->domain){
		if((r=irq_domain_dispose_mappings(intc->domain))!=0)return r;
		if((r=irq_domain_remove(intc->domain))!=0)return r;
		intc->domain=NULL;
	}
	if(intc->base){
		sun6i_r_hw_disable(intc);
		sun6i_r_write(intc,SUN6I_IRQ_PENDING(0),SUN6I_NMI_BIT);
	}
	intc->parent_domain=NULL;
	return 0;
}

static const sun6i_r_intc_variant sun6i_a31_r_intc_data={
	.first_mux_irq=19,
	.nr_mux_irqs=13,
	.mux_valid={UINT32_MAX,0xfff80000U,UINT32_MAX,0x0000000fU},
};

static const sun6i_r_intc_variant sun50i_h6_r_intc_data={
	.first_mux_irq=21,
	.nr_mux_irqs=16,
	.mux_valid={UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX},
};

static const of_match sun6i_r_intc_matches[]={
	{"allwinner,sun6i-a31-r-intc",&sun6i_a31_r_intc_data},
	{"allwinner,sun50i-h6-r-intc",&sun50i_h6_r_intc_data},
	{NULL,NULL},
};

static driver sun6i_r_intc_driver={
	.id="sun6i-r-intc",
	.name="Allwinner R_INTC",
	.type=DRIVER_INTC,
	.data_size=sizeof(sun6i_r_intc),
	.probe=sun6i_r_probe,
	.remove=sun6i_r_remove,
	.of=(of_match*)sun6i_r_intc_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sun6i_r_intc_driver);

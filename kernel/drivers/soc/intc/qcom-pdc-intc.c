/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm PDC interrupt controller, adapted from Linux qcom-pdc.c.
 */

#define TAG "qcom-pdc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>

#define PDC_MAX_REGIONS        128U
#define PDC_DRV_OFFSET         0x10000U
#define PDC_REQUIRED_SIZE      0x30000U
#define PDC_IRQ_ENABLE_BANK    0x10U
#define PDC_IRQ_ENABLE_MAX     0x30U
#define PDC_IRQ_CONFIG         0x110U
#define PDC_IRQ_CONFIG_ENABLE  BIT(3)
#define PDC_IRQ_CONFIG_MASK    0x7U
#define PDC_VERSION_REG        0x1000U
#define PDC_VERSION_3_2        0x30200U

enum pdc_irq_config{
	PDC_LEVEL_LOW=0x0,PDC_EDGE_FALLING=0x2,PDC_LEVEL_HIGH=0x4,
	PDC_EDGE_RISING=0x6,PDC_EDGE_DUAL=0x7,
};

typedef struct pdc_pin_region{
	uint32_t pin_base;
	uint32_t parent_base;
	uint32_t count;
}pdc_pin_region;

typedef struct qcom_pdc{
	device*dev;
	uint8_t*base;
	uint8_t*previous_base;
	size_t size;
	uint32_t version;
	bool x1e_quirk;
	bool parent_hwirq_binding;
	spinlock lock;
	pdc_pin_region regions[PDC_MAX_REGIONS];
	unsigned region_count;
	uint32_t pin_count;
	uint32_t hwirq_max;
	irq_chip chip;
	irq_domain*domain;
	irq_domain*parent_domain;
}qcom_pdc;

static uint32_t pdc_read(qcom_pdc*pdc,size_t offset){
	return mmio_read32(pdc->base+offset);
}

static void pdc_write_base(uint8_t*base,size_t offset,uint32_t value){
	mmio_write32(base+offset,value);
}

static void pdc_write(qcom_pdc*pdc,size_t offset,uint32_t value){
	pdc_write_base(pdc->base,offset,value);
}

static void pdc_x1e_enable_write(qcom_pdc*pdc,unsigned bank,uint32_t value){
	uint8_t*base;
	if(bank<=1U)base=pdc->previous_base,bank+=3U;
	else if(bank<=4U)base=pdc->base,bank-=2U;
	else if(bank==5U)base=pdc->base;
	else return;
	if(base)pdc_write_base(base,PDC_IRQ_ENABLE_BANK+bank*4U,value);
}

static void pdc_set_enabled_locked(qcom_pdc*pdc,unsigned pin,bool enabled){
	uint32_t value,mask;
	unsigned bank;
	if(pin>=pdc->pin_count)return;
	if(pdc->version<PDC_VERSION_3_2){
		bank=pin/32U,mask=BIT(pin%32U);
		value=pdc_read(pdc,PDC_IRQ_ENABLE_BANK+bank*4U);
		if(enabled)value|=mask;else value&=~mask;
		if(pdc->x1e_quirk)pdc_x1e_enable_write(pdc,bank,value);
		else pdc_write(pdc,PDC_IRQ_ENABLE_BANK+bank*4U,value);
	}else{
		value=pdc_read(pdc,PDC_IRQ_CONFIG+pin*4U);
		if(enabled)value|=PDC_IRQ_CONFIG_ENABLE;
		else value&=~PDC_IRQ_CONFIG_ENABLE;
		pdc_write(pdc,PDC_IRQ_CONFIG+pin*4U,value);
	}
}

/*
 * qcom,pdc-ranges name GIC SPI numbers, while GIC hwirqs count SPIs from
 * IRQ_SPI_BASE; parent hwirqs are converted at every boundary.
 */
static pdc_pin_region*pdc_find_parent_region(qcom_pdc*pdc,uint64_t hwirq){
	uint64_t spi;
	if(hwirq<IRQ_SPI_BASE)return NULL;
	spi=hwirq-IRQ_SPI_BASE;
	for(unsigned i=0;i<pdc->region_count;i++){
		pdc_pin_region*region=&pdc->regions[i];
		if(spi>=region->parent_base&&spi<(uint64_t)region->parent_base+region->count)return region;
	}
	return NULL;
}

static int pdc_hwirq_to_pin(qcom_pdc*pdc,uint64_t hwirq,uint32_t*pin){
	pdc_pin_region*region;
	if(unlikely(!pdc||!pin))return EINVAL;
	if(!pdc->parent_hwirq_binding&&hwirq<pdc->pin_count){
		*pin=(uint32_t)hwirq;
		return 0;
	}
	region=pdc->parent_hwirq_binding?pdc_find_parent_region(pdc,hwirq):NULL;
	if(!region)return ENOENT;
	*pin=region->pin_base+(uint32_t)(hwirq-IRQ_SPI_BASE-region->parent_base);
	return 0;
}

static void pdc_enable(irq_data*data){
	qcom_pdc*pdc=data?data->chip_data:NULL;
	uint32_t pin;
	uintn_t flags;
	int r;
	if(unlikely(!pdc))return;
	r=pdc_hwirq_to_pin(pdc,data->hwirq,&pin);
	if(r!=0&&r!=ENOENT)return;
	if(r==0){
		flags=spinlock_lock_irqsave(&pdc->lock);
		pdc_set_enabled_locked(pdc,pin,true);
		spinlock_unlock_irqrestore(&pdc->lock,flags);
	}
	if(data->parent_data&&data->parent_data->chip&&data->parent_data->chip->enable)
		data->parent_data->chip->enable(data->parent_data);
}

static void pdc_disable(irq_data*data){
	qcom_pdc*pdc=data?data->chip_data:NULL;
	uint32_t pin;
	uintn_t flags;
	int r;
	if(unlikely(!pdc))return;
	r=pdc_hwirq_to_pin(pdc,data->hwirq,&pin);
	if(r!=0&&r!=ENOENT)return;
	if(r==0){
		flags=spinlock_lock_irqsave(&pdc->lock);
		pdc_set_enabled_locked(pdc,pin,false);
		spinlock_unlock_irqrestore(&pdc->lock,flags);
	}
	if(data->parent_data&&data->parent_data->chip&&data->parent_data->chip->disable)
		data->parent_data->chip->disable(data->parent_data);
}

static void pdc_eoi(irq_data*data,uint64_t token){
	if(data&&data->parent_data&&data->parent_data->chip&&data->parent_data->chip->eoi)
		data->parent_data->chip->eoi(data->parent_data,token);
}

static int pdc_set_type(irq_data*data,irq_type type){
	qcom_pdc*pdc=data?data->chip_data:NULL;
	uint32_t pin;
	irq_type parent_type=type;
	uint32_t config,value;
	uintn_t flags;
	int r;
	if(unlikely(!pdc))return EINVAL;
	r=pdc_hwirq_to_pin(pdc,data->hwirq,&pin);
	if(r==ENOENT){
		if(data->parent_data&&data->parent_data->chip&&data->parent_data->chip->set_type)
			return data->parent_data->chip->set_type(data->parent_data,type);
		return ENOTSUP;
	}
	if(r!=0)return r;
	switch(type){
		case IRQ_TYPE_EDGE_RISING:config=PDC_EDGE_RISING;break;
		case IRQ_TYPE_EDGE_FALLING:
			config=PDC_EDGE_FALLING,parent_type=IRQ_TYPE_EDGE_RISING;break;
		case IRQ_TYPE_EDGE_BOTH:
			config=PDC_EDGE_DUAL,parent_type=IRQ_TYPE_EDGE_RISING;break;
		case IRQ_TYPE_LEVEL_HIGH:config=PDC_LEVEL_HIGH;break;
		case IRQ_TYPE_LEVEL_LOW:
			config=PDC_LEVEL_LOW,parent_type=IRQ_TYPE_LEVEL_HIGH;break;
		default:return EINVAL;
	}
	flags=spinlock_lock_irqsave(&pdc->lock);
	value=pdc_read(pdc,PDC_IRQ_CONFIG+(size_t)pin*4U);
	value=(value&~PDC_IRQ_CONFIG_MASK)|config;
	pdc_write(pdc,PDC_IRQ_CONFIG+(size_t)pin*4U,value);
	spinlock_unlock_irqrestore(&pdc->lock,flags);
	if(data->parent_data&&data->parent_data->chip&&data->parent_data->chip->set_type){
		r=data->parent_data->chip->set_type(data->parent_data,parent_type);
		if(!r)data->parent_data->type=parent_type;
	}
	return r;
}

static int pdc_set_affinity(irq_data*data,uint64_t cpu_mask){
	if(!data||!data->parent_data||!data->parent_data->chip||!data->parent_data->chip->set_affinity)return ENOTSUP;
	return data->parent_data->chip->set_affinity(data->parent_data,cpu_mask);
}

static pdc_pin_region*pdc_find_region(qcom_pdc*pdc,uint64_t pin){
	for(unsigned i=0;i<pdc->region_count;i++){
		pdc_pin_region*region=&pdc->regions[i];
		if(pin>=region->pin_base&&pin<(uint64_t)region->pin_base+region->count)return region;
	}
	return NULL;
}

static int pdc_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	qcom_pdc*pdc=domain?domain->host_data:NULL;
	uint64_t parent_hwirq;
	if(unlikely(!pdc||!spec||!hwirq||!type))return EINVAL;
	if(spec->param_count!=(pdc->parent_hwirq_binding?3U:2U))return EINVAL;
	if(pdc->parent_hwirq_binding){
		if(spec->param[0]==0U)parent_hwirq=(uint64_t)spec->param[1]+IRQ_SPI_BASE;
		else if(spec->param[0]==1U)parent_hwirq=(uint64_t)spec->param[1]+IRQ_PPI_BASE;
		else return EINVAL;
		*hwirq=parent_hwirq;
		*type=(irq_type)(spec->param[2]&0xfU);
	}else *hwirq=spec->param[0],*type=(irq_type)spec->param[1];
	if(*hwirq>=pdc->hwirq_max)return EINVAL;
	return 0;
}

static int pdc_map(irq_domain*domain,irq_data*data){
	qcom_pdc*pdc=domain?domain->host_data:NULL;
	pdc_pin_region*region;
	irq_type parent_type=data?data->type:IRQ_TYPE_NONE;
	uint64_t parent_hwirq;
	unsigned parent_irq;
	int r;
	if(unlikely(!pdc||!data))return EINVAL;
	if(!pdc->parent_hwirq_binding){
		if(data->hwirq>=pdc->pin_count)return EINVAL;
		region=pdc_find_region(pdc,data->hwirq);
		if(!region)return ENOENT;
		parent_hwirq=IRQ_SPI_BASE+(uint64_t)region->parent_base+data->hwirq-region->pin_base;
	}else{
		parent_hwirq=data->hwirq;
		region=pdc_find_parent_region(pdc,parent_hwirq);
	}
	if(region){
		if(parent_type==IRQ_TYPE_EDGE_FALLING||parent_type==IRQ_TYPE_EDGE_BOTH)
			parent_type=IRQ_TYPE_EDGE_RISING;
		else if(parent_type==IRQ_TYPE_LEVEL_LOW)parent_type=IRQ_TYPE_LEVEL_HIGH;
	}
	parent_irq=irq_find_mapping(pdc->parent_domain,parent_hwirq);
	if(parent_irq==IRQ_SPURIOUS&&(r=irq_domain_create_mapping(pdc->parent_domain,parent_hwirq,parent_type,&parent_irq))!=0)return r;
	if(!(data->parent_data=irq_get_data(parent_irq)))return EPROBE_DEFER;
	data->chip=&pdc->chip,data->chip_data=pdc;
	data->flags|=data->parent_data->flags&(IRQ_DATA_PER_CPU|IRQ_DATA_MSI);
	if(data->type!=IRQ_TYPE_NONE)return pdc_set_type(data,data->type);
	return 0;
}

static const irq_domain_ops pdc_domain_ops={
	.translate=pdc_translate,
	.map=pdc_map,
};

static int pdc_parse_ranges(qcom_pdc*pdc){
	int cells=of_count_u32(&pdc->dev->of,"qcom,pdc-ranges");
	uint64_t max_pins;
	bool preset=false;
	int r;
	if(cells==-FDT_ERR_NOTFOUND&&(
		of_is_compatible(&pdc->dev->of,"qcom,pdc-sdm845-v2")||
		of_is_compatible(&pdc->dev->of,"qcom,sdm845-pdc")
	)){
		static const pdc_pin_region sdm845_regions[]={
			{0U,480U,94U},{94U,609U,15U},{115U,630U,7U},
		};
		memcpy(pdc->regions,sdm845_regions,sizeof(sdm845_regions));
		pdc->region_count=ARRAY_SIZE(sdm845_regions);
		pdc->pin_count=122U;
		cells=(int)(pdc->region_count*3U);
		preset=true;
	}
	if(cells<=0||cells%3||cells/3>(int)PDC_MAX_REGIONS)return EINVAL;
	if(!preset)pdc->region_count=(unsigned)cells/3U;
	for(unsigned i=0;!preset&&i<pdc->region_count;i++){
		pdc_pin_region*region=&pdc->regions[i];
		uint64_t pin_end,parent_end;
		if((r=of_read_u32_index(&pdc->dev->of,"qcom,pdc-ranges",(int)i*3,&region->pin_base))!=0)return r;
		if((r=of_read_u32_index(&pdc->dev->of,"qcom,pdc-ranges",(int)i*3+1,&region->parent_base))!=0)return r;
		if((r=of_read_u32_index(&pdc->dev->of,"qcom,pdc-ranges",(int)i*3+2,&region->count))!=0)return r;
		if(!region->count)return EINVAL;
		pin_end=(uint64_t)region->pin_base+region->count;
		parent_end=(uint64_t)region->parent_base+region->count;
		if(pin_end>UINT32_MAX||parent_end>UINT32_MAX)return EOVERFLOW;
		for(unsigned j=0;j<i;j++){
			const pdc_pin_region*other=&pdc->regions[j];
			uint64_t other_end=(uint64_t)other->pin_base+other->count;
			if(region->pin_base<other_end&&other->pin_base<pin_end)
				return EINVAL;
		}
		if(pin_end>pdc->pin_count)pdc->pin_count=(uint32_t)pin_end;
	}
	if(!pdc->pin_count||pdc->size<=PDC_IRQ_CONFIG)return ERANGE;
	pdc->hwirq_max=pdc->pin_count;
	if(pdc->parent_hwirq_binding)
		pdc->hwirq_max=(uint32_t)MIN(pdc->parent_domain->hwirq_max,(uint64_t)UINT32_MAX);
	max_pins=(pdc->size-PDC_IRQ_CONFIG)/sizeof(uint32_t);
	if(pdc->pin_count>max_pins)return ERANGE;
	if(pdc->version<PDC_VERSION_3_2){
		uint64_t last_bank=(pdc->pin_count-1U)/32U;
		uint64_t last_reg=PDC_IRQ_ENABLE_BANK+last_bank*sizeof(uint32_t);
		if(last_reg>pdc->size-sizeof(uint32_t))return ERANGE;
		/* The X1E write-remap hardware only defines banks zero through five. */
		if(pdc->x1e_quirk&&last_bank>5U)return ERANGE;
	}
	for(unsigned i=0;i<pdc->region_count;i++){
		const pdc_pin_region*region=&pdc->regions[i];
		uint32_t end=region->pin_base+region->count;
		for(uint32_t pin=region->pin_base;pin<end;pin++)
			pdc_set_enabled_locked(pdc,pin,false);
	}
	return 0;
}

static uint8_t*pdc_map_physical(uint64_t physical,size_t length){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uintn_t address=mm_map_kernel_phy_mem(
		(uintn_t)physical,length,MEM_MMIO,flags
	);
	return address?(uint8_t*)address:NULL;
}

static int qcom_pdc_probe(device*dev){
	qcom_pdc*pdc;
	device_mem*resource;
	of_node parent_node;
	fdt tree;
	uint32_t interrupt_cells;
	int r;
	if(unlikely(!dev||!(pdc=dev->data)||!(resource=dev->res)))RET(ENODEV);
	memzero(pdc,sizeof(*pdc)),pdc->dev=dev,pdc->size=resource->length;
	spinlock_init(&pdc->lock);
	pdc->base=(uint8_t*)(uintptr_t)resource->base;
	if(resource->length<PDC_REQUIRED_SIZE){
		if(!(pdc->base=pdc_map_physical(resource->real,PDC_REQUIRED_SIZE)))
			RET(ENOMEM);
		pdc->size=PDC_REQUIRED_SIZE;
	}
	if(of_is_compatible(&dev->of,"qcom,x1e80100-pdc")){
		if(resource->real<PDC_DRV_OFFSET)RET(ENOMEM);
		pdc->previous_base=pdc_map_physical(resource->real-PDC_DRV_OFFSET,PDC_IRQ_ENABLE_MAX);
		if(!pdc->previous_base)RET(ENOMEM);
		pdc->x1e_quirk=true;
	}
	pdc->version=pdc_read(pdc,PDC_VERSION_REG);
	if((r=of_irq_get_parent(&dev->of,&parent_node))!=0)return r;
	tree=of_node_get_fdt(&parent_node);
	if(unlikely(!tree))RET(EPROBE_DEFER);
	pdc->parent_domain=irq_domain_find(tree,parent_node.node);
	if(unlikely(!pdc->parent_domain))RET(EPROBE_DEFER);
	if((r=of_read_u32(&dev->of,"#interrupt-cells",&interrupt_cells))!=0)return r;
	if(interrupt_cells!=2U&&interrupt_cells!=3U)return ENOTSUP;
	pdc->parent_hwirq_binding=interrupt_cells==3U;
	if((r=pdc_parse_ranges(pdc))!=0)return r;
	pdc->chip=(irq_chip){
		.name="qcom-pdc",
		.data=pdc,
		.enable=pdc_enable,
		.disable=pdc_disable,
		.eoi=pdc_eoi,
		.set_type=pdc_set_type,
		.set_affinity=pdc_set_affinity,
	};
	pdc->domain=irq_domain_create(
		"qcom-pdc",
		of_node_get_fdt(&dev->of),dev->of.node,pdc->hwirq_max,
		&pdc->chip,&pdc_domain_ops,pdc,pdc->parent_domain,0
	);
	if(!pdc->domain)return errno?:ENOMEM;
	dev_info(
		dev,"Qualcomm PDC v%u.%u, %u pin regions, %u pins",
		(pdc->version>>16)&0xffU,(pdc->version>>8)&0xffU,pdc->region_count,pdc->pin_count
	);
	return 0;
}

static const of_match qcom_pdc_of_match[]={
	{"qcom,x1e80100-pdc",NULL},
	{"qcom,pdc",NULL},
	{"qcom,pdc-sdm845-v2",NULL},
	{"qcom,sdm845-pdc",NULL},
	{NULL,NULL},
};

static driver qcom_pdc_intc_driver={
	.id="qcom-pdc",
	.name="Qualcomm PDC interrupt controller",
	.type=DRIVER_INTC,
	.data_size=sizeof(qcom_pdc),
	.probe=qcom_pdc_probe,
	.of=(of_match*)qcom_pdc_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_pdc_intc_driver);

/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * ARM GICv2m MSI frame
 */

#define TAG "gic-v2m"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/spinlock.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/irq.h>
#include<kernel/pci.h>

#define V2M_MSI_TYPER       0x008
#define V2M_MSI_SETSPI_NS   0x040

struct gic_v2m{
	device*dev;
	void*base;
	unsigned first,count;
	uint64_t used[16];
	spinlock lock;
};

static int v2m_alloc(
	void*data,uint32_t devid,unsigned*irq,uint64_t*address,uint32_t*message
){
	struct gic_v2m*v=data;
	(void)devid;
	if(unlikely(!v||!irq||!address||!message))RET(EINVAL);
	spinlock_lock(&v->lock);
	for(unsigned i=0;i<v->count;i++)if(!(v->used[i>>6]&BIT(i&63))){
		v->used[i>>6]|=BIT(i&63);
		spinlock_unlock(&v->lock);
		*irq=v->first+i;
		*address=v->dev->res->real+V2M_MSI_SETSPI_NS;
		*message=*irq;
		return 0;
	}
	spinlock_unlock(&v->lock);
	RET(ENOSPC);
}

static void v2m_free(void*data,unsigned irq){
	struct gic_v2m*v=data;
	if(!v||irq<v->first||irq-v->first>=v->count)return;
	unsigned i=irq-v->first;
	spinlock_lock(&v->lock);
	v->used[i>>6]&=~BIT(i&63);
	spinlock_unlock(&v->lock);
}

static const struct pci_msi_ops v2m_ops={
	.alloc=v2m_alloc,
	.free=v2m_free,
};

static int gic_v2m_probe(device*dev){
	uint32_t typer;
	struct gic_v2m*v;
	if(unlikely(!dev||!dev->res||dev->res->length<=V2M_MSI_SETSPI_NS))RET(EINVAL);
	v=dev->data,v->dev=dev,v->base=(void*)(uintptr_t)dev->res->base;
	spinlock_init(&v->lock);
	typer=mmio_read32((uint8_t*)v->base+V2M_MSI_TYPER);
	v->first=(typer>>16)&0x3ff,v->count=typer&0x3ff;
	if(v->first<IRQ_SPI_BASE||v->first>=IRQ_COUNT||!v->count)RET(ENODEV);
	v->count=MIN(v->count,MIN(IRQ_COUNT-v->first,ARRAYLEN(v->used)*64));
	CHKRET(pci_msi_controller_register(
		of_node_get_fdt(&dev->of),dev->of.node,&v2m_ops,v
	));
	dev_info(dev,"GICv2m MSI frame: SPI %u-%u",v->first,v->first+v->count-1);
	return 0;
}

static of_match gic_v2m_of_match[]={{"arm,gic-v2m-frame",NULL},{NULL,NULL}};

static driver gic_v2m_driver={
	.id        = "gic-v2m",
	.name      = "ARM GICv2m MSI frame",
	.type      = DRIVER_INTC,
	.data_size = sizeof(struct gic_v2m),
	.probe     = gic_v2m_probe,
	.of        = gic_v2m_of_match,
	.features  = {.mmio=true},
};

REGISTER_DRIVER(gic_v2m_driver);

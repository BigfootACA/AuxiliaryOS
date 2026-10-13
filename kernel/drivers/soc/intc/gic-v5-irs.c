/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM GICv5 Interrupt Routing Service configuration frame.
 */

#define TAG "gic-v5-irs"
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
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/dma.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<platform.h>
#include"gic-v5.h"

#define IRS_IDR0 0x0000U
#define IRS_IDR1 0x0004U
#define IRS_IDR2 0x0008U
#define IRS_IDR5 0x0014U
#define IRS_IDR6 0x0018U
#define IRS_IDR7 0x001cU
#define IRS_CR0  0x0080U
#define IRS_CR1  0x0084U
#define IRS_SPI_SELR 0x0108U
#define IRS_SPI_CFGR 0x0114U
#define IRS_SPI_STATUSR 0x0118U
#define IRS_PE_SELR 0x0140U
#define IRS_PE_STATUSR 0x0144U
#define IRS_PE_CR0 0x0148U
#define IRS_IST_BASER 0x0180U
#define IRS_IST_CFGR 0x0190U
#define IRS_IST_STATUSR 0x0194U
#define IRS_CR0_ENABLE BIT(0)
#define IRS_CR0_IDLE BIT(1)
#define IRS_IDR2_LPI BIT(5)
#define IRS_IST_BASER_ADDR_MASK 0x00ffffffffffffc0ULL
#define IRS_IST_BASER_VALID BIT(0)
#define IRS_IST_STATUS_IDLE BIT(0)
#define IRS_SPI_STATUS_VALID BIT(1)
#define IRS_SPI_STATUS_IDLE BIT(0)
#define IRS_PE_STATUS_VALID BIT(1)
#define IRS_PE_STATUS_IDLE BIT(0)
#define IRS_PE_ENABLE BIT(0)

typedef struct gic_v5_irs{
	struct gic_v5_irs*next;
	void*base;
	unsigned spi_min;
	unsigned spi_count;
	unsigned lpi_bits;
	void*ist;
	dma_addr_t ist_dma;
	size_t ist_size;
	uint16_t iaffid[64];
	uint64_t cpu_mask;
	spinlock lock;
}gic_v5_irs;

static gic_v5_irs*irs_nodes;
static spinlock irs_nodes_lock=spinlock_initiator;

static gic_v5_irs*irs_for_spi(uint32_t hwirq){
	gic_v5_irs*irs=__atomic_load_n(&irs_nodes,__ATOMIC_ACQUIRE);
	for(;irs;irs=irs->next)if(irs->spi_count&&hwirq>=irs->spi_min&&hwirq-irs->spi_min<irs->spi_count)return irs;
	return NULL;
}

static gic_v5_irs*irs_for_cpu(unsigned index){
	gic_v5_irs*irs;
	if(index>=64)return NULL;
	irs=__atomic_load_n(&irs_nodes,__ATOMIC_ACQUIRE);
	for(;irs;irs=irs->next)if(irs->cpu_mask&BIT(index))return irs;
	return NULL;
}

static int irs_wait32(gic_v5_irs*irs,unsigned offset,uint32_t mask){
	for(unsigned timeout=0;timeout<1000000;timeout++){
		if(mmio_read32((uint8_t*)irs->base+offset)&mask)return 0;
		mem_barrier();
	}
	return ETIMEDOUT;
}

static int irs_enable_pe(gic_v5_irs*irs,uint16_t iaffid){
	uint32_t status;
	mmio_write32((uint8_t*)irs->base+IRS_PE_SELR,iaffid);
	if(irs_wait32(irs,IRS_PE_STATUSR,IRS_PE_STATUS_IDLE)!=0)return ETIMEDOUT;
	status=mmio_read32((uint8_t*)irs->base+IRS_PE_STATUSR);
	if(!(status&IRS_PE_STATUS_VALID))return ENODEV;
	mmio_write32((uint8_t*)irs->base+IRS_PE_CR0,IRS_PE_ENABLE);
	return irs_wait32(irs,IRS_PE_STATUSR,IRS_PE_STATUS_IDLE);
}

int gic_v5_irs_cpu_to_iaffid(unsigned cpu_index,uint16_t*out){
	gic_v5_irs*irs;
	if(unlikely(!out||cpu_index>=64))return EINVAL;
	if(!(irs=irs_for_cpu(cpu_index)))return irs_nodes?ENODEV:EPROBE_DEFER;
	*out=irs->iaffid[cpu_index];
	return 0;
}

int gic_v5_irs_register_cpu(unsigned cpu_index){
	gic_v5_irs*irs;
	if(cpu_index>=64)return EINVAL;
	if(!(irs=irs_for_cpu(cpu_index)))return irs_nodes?ENODEV:EPROBE_DEFER;
	return irs_enable_pe(irs,irs->iaffid[cpu_index]);
}

int gic_v5_irs_spi_valid(uint32_t hwirq){
	if(irs_for_spi(hwirq))return 0;
	return irs_nodes?ERANGE:EPROBE_DEFER;
}

unsigned gic_v5_irs_lpi_bits(void){
	unsigned bits=0;
	gic_v5_irs*irs=__atomic_load_n(&irs_nodes,__ATOMIC_ACQUIRE);
	for(;irs;irs=irs->next)bits=bits?MIN(bits,irs->lpi_bits):irs->lpi_bits;
	return bits;
}

int gic_v5_irs_set_spi_type(uint32_t hwirq,irq_type type){
	gic_v5_irs*irs;
	uintn_t flags;
	uint32_t level,status;
	int r;
	switch(type){
		case IRQ_TYPE_EDGE_RISING:
		case IRQ_TYPE_EDGE_FALLING:level=0;break;
		case IRQ_TYPE_LEVEL_HIGH:
		case IRQ_TYPE_LEVEL_LOW:level=1;break;
		default:return EINVAL;
	}
	if(!(irs=irs_for_spi(hwirq)))return EPROBE_DEFER;
	flags=spinlock_lock_irqsave(&irs->lock);
	mmio_write32((uint8_t*)irs->base+IRS_SPI_SELR,hwirq&0x00ffffffU);
	r=irs_wait32(irs,IRS_SPI_STATUSR,IRS_SPI_STATUS_IDLE);
	status=mmio_read32((uint8_t*)irs->base+IRS_SPI_STATUSR);
	if(!r&&!(status&IRS_SPI_STATUS_VALID))r=EIO;
	if(!r){
		mmio_write32((uint8_t*)irs->base+IRS_SPI_CFGR,level);
		r=irs_wait32(irs,IRS_SPI_STATUSR,IRS_SPI_STATUS_IDLE);
	}
	spinlock_unlock_irqrestore(&irs->lock,flags);
	return r;
}

static int irs_read_affinities(device*dev,gic_v5_irs*irs){
	fdt tree=of_node_get_fdt(&dev->of);
	int cpus=of_count_u32(&dev->of,"cpus");
	int affs=of_count_u16(&dev->of,"arm,iaffids");
	if(cpus<=0||affs!=cpus)return EINVAL;
	for(int i=0;i<cpus;i++){
		uint32_t phandle;
		uint16_t iaffid;
		if(of_read_u32_index(&dev->of,"cpus",i,&phandle)<0)return EINVAL;
		if(of_read_u16_index(&dev->of,"arm,iaffids",i,&iaffid)<0)return EINVAL;
		for(unsigned n=0;n<ARRAYLEN(cpus_virt_map)&&n<64;n++){
			cpu*c=cpus_virt_map[n];
			if(!c||c->of.fdt!=dev->of.fdt||fdt_get_phandle(tree,c->of.node)!=phandle)continue;
			irs->iaffid[n]=iaffid,irs->cpu_mask|=BIT(n);
			break;
		}
	}
	return irs->cpu_mask?0:ENODEV;
}

static int gicv5_irs_probe(device*dev){
	gic_v5_irs*irs;
	uint32_t idr,cr;
	unsigned id_bits,min_bits,n;
	uintn_t flags;
	int r;
	if(unlikely(!dev||!(irs=dev->data)||!dev->res||dev->res->length<0x200))return EINVAL;
	irs->base=(void*)(uintn_t)dev->res->base;
	spinlock_init(&irs->lock);
	idr=mmio_read32((uint8_t*)irs->base+IRS_IDR2);
	if(!(idr&IRS_IDR2_LPI))return ENOTSUP;
	id_bits=idr&0x1fU,min_bits=(idr>>6)&0xfU;
	irs->lpi_bits=MIN(MIN(id_bits,MAX(12U,min_bits)),14U);
	if(irs->lpi_bits<min_bits||irs->lpi_bits<1)return ENOTSUP;
	n=MAX(5U,irs->lpi_bits+1U);
	irs->ist_size=(size_t)1U<<(n+1U);
	irs->ist=dma_alloc_coherent(dev,irs->ist_size,&irs->ist_dma);
	if(!irs->ist)return ENOMEM;
	if(irs->ist_dma&~IRS_IST_BASER_ADDR_MASK){
		dma_free_coherent(dev,irs->ist_size,irs->ist,irs->ist_dma);
		irs->ist=NULL;return ERANGE;
	}
	memzero(irs->ist,irs->ist_size);
	mmio_write32((uint8_t*)irs->base+IRS_IST_CFGR,irs->lpi_bits&0x1fU);
	mmio_write64(
		(uint8_t*)irs->base+IRS_IST_BASER,
		(irs->ist_dma&IRS_IST_BASER_ADDR_MASK)|IRS_IST_BASER_VALID
	);
	if((r=irs_wait32(irs,IRS_IST_STATUSR,IRS_IST_STATUS_IDLE))!=0)goto fail_ist;
	idr=mmio_read32((uint8_t*)irs->base+IRS_IDR7);
	irs->spi_min=idr&0x00ffffffU;
	idr=mmio_read32((uint8_t*)irs->base+IRS_IDR6);
	irs->spi_count=idr&0x00ffffffU;
	/* Inner-shareable write-back tables, with the IRS left enabled. */
	mmio_write32(
		(uint8_t*)irs->base+IRS_CR1,
		BIT(15)|BIT(14)|BIT(13)|BIT(12)|BIT(10)|BIT(8)|BIT(7)|BIT(6)|BIT(4)|BIT(2)|BIT(1)|BIT(0)
	);
	cr=mmio_read32((uint8_t*)irs->base+IRS_CR0)|IRS_CR0_ENABLE;
	mmio_write32((uint8_t*)irs->base+IRS_CR0,cr);
	if((r=irs_wait32(irs,IRS_CR0,IRS_CR0_IDLE))!=0)goto fail_ist;
	if((r=irs_read_affinities(dev,irs))!=0)goto fail_ist;
	flags=spinlock_lock_irqsave(&irs_nodes_lock);
	irs->next=irs_nodes;
	__atomic_store_n(&irs_nodes,irs,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&irs_nodes_lock,flags);
	for(unsigned i=0;i<64;i++)if(irs->cpu_mask&BIT(i))
		(void)irs_enable_pe(irs,irs->iaffid[i]);
	dev_info(
		dev,"GICv5 IRS: SPI range %u-%u, LPI ID bits %u",
		irs->spi_min,irs->spi_count?irs->spi_min+irs->spi_count-1:irs->spi_min,irs->lpi_bits
	);
	return 0;

fail_ist:
	dma_free_coherent(dev,irs->ist_size,irs->ist,irs->ist_dma);
	irs->ist=NULL;
	return r;
}

static const char gic_v5_irs_name[]="ARM GICv5 IRS";
static const of_match gic_v5_irs_of_match[]={
	{"arm,gic-v5-irs",gic_v5_irs_name},
	{NULL,NULL},
};

static driver gic_v5_irs_driver={
	.id="arm-gic-v5-irs",
	.name="ARM GICv5 Interrupt Routing Service",
	.type=DRIVER_INTC,
	.data_size=sizeof(gic_v5_irs),
	.probe=gicv5_irs_probe,
	.of=(of_match*)gic_v5_irs_of_match,
	.features={
		.mmio=true,
		.early=true,
	},
};

REGISTER_DRIVER(gic_v5_irs_driver);

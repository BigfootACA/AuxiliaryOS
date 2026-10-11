/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM Generic Interrupt Controller v3/v4 physical interface, adapted from
 * Linux drivers/irqchip/irq-gic-v3.c.
 */

#define TAG "gic-v3"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/context.h>
#include<kernel/task.h>
#include<kernel/driver.h>
#include<kernel/dma.h>
#include<kernel/driver/cpu.h>
#include<kernel/irq.h>
#include<platform.h>
#include"gic-common.h"
#include"gic-its.h"
#include"gic-v3.h"

#define GICD_PIDR2             0xffe8U
#define GICD_PIDR2_ARCH_MASK   0xf0U
#define GICD_PIDR2_ARCH_V3     0x30U
#define GICD_PIDR2_ARCH_V4     0x40U
#define GICD_IGROUPRNE         0x1000U
#define GICD_ISENABLERNE       0x1200U
#define GICD_ICENABLERNE       0x1400U
#define GICD_ICPENDRNE         0x1800U
#define GICD_ICACTIVERNE       0x1c00U
#define GICD_IPRIORITYRNE      0x2000U
#define GICD_ICFGRNE           0x3000U
#define GICD_IROUTERNE         0x8000U

#define GICR_CTLR              0x0000U
#define GICR_TYPER             0x0008U
#define GICR_WAKER             0x0014U
#define GICR_PROPBASER         0x0070U
#define GICR_PENDBASER         0x0078U
#define GICR_TYPER_PLPIS       BIT(0)
#define GICR_TYPER_VLPIS       BIT(1)
#define GICR_TYPER_LAST        BIT(4)
#define GICR_WAKER_SLEEP       BIT(1)
#define GICR_WAKER_ASLEEP      BIT(2)
#define GICR_CTLR_ENABLE_LPIS  BIT(0)
#define GICR_CTLR_RWP          BIT(3)
#define GICR_SGI_BASE          0x10000U
#define GICR_FRAME_SIZE        0x20000U
#define GICR_VLPI_FRAME_SIZE   0x40000U

#define GICR_BASER_SHAREABLE   (1ULL<<10)
#define GICR_BASER_CACHEABLE   (7ULL<<7)
#define GICR_PENDBASER_PTZ     (1ULL<<62)
#define GIC_LPI_GROUP1         BIT(1)
#define GIC_LPI_ENABLED        BIT(0)
#define GIC_LPI_TABLE_ALIGN    SIZE_64KB

#if defined(__aarch64__)

struct gic_v3{
	gic_common common;
	device*dev;
	device_mem*redists;
	uint64_t redist_stride;
	unsigned espis;
	unsigned eppis;
	unsigned lpi_id_bits;
	bool lpis;
	bool lpi_ready;
	uint8_t*lpi_props;
	dma_addr_t lpi_props_dma;
	void**lpi_pending;
	dma_addr_t*lpi_pending_dma;
	spinlock lpi_lock;
	irq_chip chip;
	irq_domain*domain;
};

static uint64_t gicv3_read_iar(void){
	uint64_t value;
	__asm__ volatile("mrs %0, ICC_IAR1_EL1":"=r"(value));
	return value;
}

static void gicv3_write_eoir(uint64_t value){
	__asm__ volatile("msr ICC_EOIR1_EL1, %0"::"r"(value):"memory");
}

static uint64_t gicv3_read_sre(void){
	uint64_t value;
	__asm__ volatile("mrs %0, ICC_SRE_EL1":"=r"(value));
	return value;
}

static void gicv3_write_sre(uint64_t value){
	__asm__ volatile("msr ICC_SRE_EL1, %0"::"r"(value):"memory");
}

static void gicv3_write_pmr(uint64_t value){
	__asm__ volatile("msr ICC_PMR_EL1, %0"::"r"(value):"memory");
}

static void gicv3_write_bpr1(uint64_t value){
	__asm__ volatile("msr ICC_BPR1_EL1, %0"::"r"(value):"memory");
}

static uint64_t gicv3_read_ctlr(void){
	uint64_t value;
	__asm__ volatile("mrs %0, ICC_CTLR_EL1":"=r"(value));
	return value;
}

static void gicv3_write_ctlr(uint64_t value){
	__asm__ volatile("msr ICC_CTLR_EL1, %0"::"r"(value):"memory");
}

static void gicv3_write_grpen1(uint64_t value){
	__asm__ volatile("msr ICC_IGRPEN1_EL1, %0"::"r"(value):"memory");
}

static void gicv3_write_sgi1r(uint64_t value){
	__asm__ volatile("msr ICC_SGI1R_EL1, %0"::"r"(value):"memory");
}

static void gicv3_isb(void){__asm__ volatile("isb":::"memory");}

static uint32_t mpidr_affinity(uint64_t mpidr){
	return (uint32_t)((mpidr&0x00ffffffULL)|((mpidr>>8)&0xff000000ULL));
}

static void*gic_v3_rdist_for_cpu(gic_v3*gic,unsigned index,uint64_t*phys){
	cpu*target;
	uint32_t affinity;
	if(index>=ARRAYLEN(cpus_virt_map)||(target=cpus_virt_map[index])==NULL)return NULL;
	affinity=mpidr_affinity(target->cpu_id);
	for(device_mem*region=gic->redists;region;region=region->next){
		uint64_t offset=0;
		while(offset+GICR_FRAME_SIZE<=region->length){
			void*base=(void*)(uintn_t)(region->base+offset);
			uint64_t typer=mmio_read64((uint8_t*)base+GICR_TYPER);
			if((uint32_t)(typer>>32)==affinity){
				if(phys)*phys=region->real+offset;
				return base;
			}
			if(typer&GICR_TYPER_LAST)break;
			offset+=gic->redist_stride?:
				((typer&GICR_TYPER_VLPIS)?GICR_VLPI_FRAME_SIZE:GICR_FRAME_SIZE);
		}
	}
	return NULL;
}

static void*gic_v3_current_rdist(gic_v3*gic,uint64_t*phys){
	cpu*current=cpu_get_current();
	return current?gic_v3_rdist_for_cpu(gic,(unsigned)current->index,phys):NULL;
}

static int gic_v3_wait_rdist(void*rdist,unsigned offset,unsigned mask,bool set){
	for(unsigned timeout=0;timeout<1000000;timeout++){
		bool value=(mmio_read32((uint8_t*)rdist+offset)&mask)!=0;
		if(value==set)return 0;
		mem_barrier();
	}
	return ETIMEDOUT;
}

static void*gic_v3_irq_base(gic_v3*gic,uint64_t hwirq,unsigned*offset,
	unsigned standard,unsigned extended){
	if(hwirq<IRQ_SPI_BASE){
		void*rdist=gic_v3_current_rdist(gic,NULL);
		if(!rdist)return NULL;
		*offset=GICR_SGI_BASE+standard+(unsigned)(hwirq/32)*4;
		return rdist;
	}
	if(hwirq<GIC_INTID_SPURIOUS){
		*offset=standard+(unsigned)(hwirq/32)*4;
		return gic->common.dist;
	}
	if(hwirq>=GIC_EPPI_BASE&&hwirq<GIC_EPPI_BASE+gic->eppis){
		void*rdist=gic_v3_current_rdist(gic,NULL);
		if(!rdist)return NULL;
		*offset=GICR_SGI_BASE+extended+
			(unsigned)((hwirq-GIC_EPPI_BASE)/32)*4;
		return rdist;
	}
	if(hwirq>=GIC_ESPI_BASE&&hwirq<GIC_ESPI_BASE+gic->espis){
		*offset=extended+(unsigned)((hwirq-GIC_ESPI_BASE)/32)*4;
		return gic->common.dist;
	}
	return NULL;
}

static uint64_t gic_v3_ack(irq_chip*chip){
	(void)chip;
	return gicv3_read_iar();
}

static uint64_t gic_v3_hwirq(irq_chip*chip,uint64_t token){
	uint64_t intid=token&0xffffffU;
	(void)chip;
	return intid>=1020&&intid<=1023?UINT64_MAX:intid;
}

static void gic_v3_eoi(irq_data*data,uint64_t token){
	(void)data;
	gicv3_write_eoir(token);
	gicv3_isb();
}

static void gic_v3_enable(irq_data*data){
	gic_v3*gic=data->chip_data;
	unsigned offset;
	void*base;
	if(data->hwirq>=IRQ_LPI_BASE){
		(void)gic_v3_lpi_set_enabled(gic,(uint32_t)data->hwirq,true);
		return;
	}
	base=gic_v3_irq_base(gic,data->hwirq,&offset,GICD_ISENABLER,GICD_ISENABLERNE);
	if(base)mmio_write32((uint8_t*)base+offset,BIT((unsigned)data->hwirq%32));
}

static void gic_v3_disable(irq_data*data){
	gic_v3*gic=data->chip_data;
	unsigned offset;
	void*base;
	if(data->hwirq>=IRQ_LPI_BASE){
		(void)gic_v3_lpi_set_enabled(gic,(uint32_t)data->hwirq,false);
		return;
	}
	base=gic_v3_irq_base(gic,data->hwirq,&offset,GICD_ICENABLER,GICD_ICENABLERNE);
	if(base)mmio_write32((uint8_t*)base+offset,BIT((unsigned)data->hwirq%32));
}

static int gic_v3_set_type(irq_data*data,irq_type type){
	gic_v3*gic=data->chip_data;
	void*base;
	uint32_t value,mask;
	unsigned offset,shift;
	uintn_t flags;
	bool per_cpu;
	if(type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_LEVEL_HIGH)return ENOTSUP;
	if(data->hwirq>=IRQ_LPI_BASE)
		return type==IRQ_TYPE_EDGE_RISING?0:ENOTSUP;
	if(data->hwirq<16)return type==IRQ_TYPE_EDGE_RISING?0:EINVAL;
	base=gic_v3_irq_base(gic,data->hwirq,&offset,GICD_ICFGR,GICD_ICFGRNE);
	if(!base)return EINVAL;
	per_cpu=data->hwirq<IRQ_SPI_BASE||
		(data->hwirq>=GIC_EPPI_BASE&&data->hwirq<GIC_EPPI_BASE+gic->eppis);
	shift=(unsigned)(data->hwirq%16)*2,mask=BIT(shift+1);
	flags=spinlock_lock_irqsave(&gic->common.lock);
	value=mmio_read32((uint8_t*)base+offset);
	if(type==IRQ_TYPE_EDGE_RISING)value|=mask;else value&=~mask;
	mmio_write32((uint8_t*)base+offset,value);
	spinlock_unlock_irqrestore(&gic->common.lock,flags);
	if((mmio_read32((uint8_t*)base+offset)&mask)==(value&mask)||per_cpu)return 0;
	return EIO;
}

static cpu*gic_v3_target_cpu(uint64_t mask){
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map)&&i<64;i++)
		if((mask&BIT(i))&&cpus_virt_map[i]&&
		   cpus_virt_map[i]->status==CPU_RUNNING)return cpus_virt_map[i];
	return NULL;
}

static int gic_v3_set_affinity(irq_data*data,uint64_t cpu_mask){
	gic_v3*gic=data->chip_data;
	cpu*target;
	unsigned offset;
	if(data->hwirq<IRQ_SPI_BASE)return EINVAL;
	if(data->hwirq>=IRQ_LPI_BASE)return ENOTSUP;
	if(!(target=gic_v3_target_cpu(cpu_mask)))return ENODEV;
	if(data->hwirq<GIC_INTID_SPURIOUS)
		offset=GICD_IROUTER+(unsigned)data->hwirq*8;
	else if(data->hwirq>=GIC_ESPI_BASE&&data->hwirq<GIC_ESPI_BASE+gic->espis)
		offset=GICD_IROUTERNE+(unsigned)(data->hwirq-GIC_ESPI_BASE)*8;
	else return EINVAL;
	gicd_write64(&gic->common,offset,target->cpu_id&0xff00ffffffULL);
	return 0;
}

static int gic_v3_send_ipi(irq_chip*chip,unsigned sgi,uint64_t cpu_mask){
	(void)chip;
	if(sgi>=16||!cpu_mask)return EINVAL;
	mem_barrier();
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map)&&i<64;i++){
		cpu*target;
		uint64_t mpidr,sgi1r;
		if(!(cpu_mask&BIT(i))||!(target=cpus_virt_map[i]))continue;
		mpidr=target->cpu_id;
		sgi1r=((mpidr>>32)&0xffULL)<<48;
		sgi1r|=((mpidr>>16)&0xffULL)<<32;
		sgi1r|=(uint64_t)sgi<<24;
		sgi1r|=((mpidr>>8)&0xffULL)<<16;
		sgi1r|=BIT(mpidr&0xfULL);
		gicv3_write_sgi1r(sgi1r);
	}
	gicv3_isb();
	return 0;
}

static int gic_v3_lpi_init_cpu(gic_v3*gic){
	cpu*current=cpu_get_current();
	void*rdist;
	uint64_t prop,pend;
	unsigned index;
	if(!gic->lpi_ready)return 0;
	if(!current||(index=(unsigned)current->index)>=ARRAYLEN(cpus_virt_map))return ENODEV;
	if(!(rdist=gic_v3_rdist_for_cpu(gic,index,NULL))||
	   !(mmio_read64((uint8_t*)rdist+GICR_TYPER)&GICR_TYPER_PLPIS))return ENOTSUP;
	if(!gic->lpi_pending[index])return ENOMEM;
	prop=gic->lpi_props_dma|GICR_BASER_SHAREABLE|GICR_BASER_CACHEABLE|
		((gic->lpi_id_bits-1)&0x1fU);
	pend=gic->lpi_pending_dma[index]|GICR_BASER_SHAREABLE|
		GICR_BASER_CACHEABLE;
	uint32_t control=mmio_read32((uint8_t*)rdist+GICR_CTLR);
	if(control&GICR_CTLR_ENABLE_LPIS){
		uint64_t property=mmio_read64((uint8_t*)rdist+GICR_PROPBASER);
		uint64_t pending=mmio_read64((uint8_t*)rdist+GICR_PENDBASER);
		const uint64_t property_address=UINT64_C(0x000ffffffffff000);
		const uint64_t pending_address=UINT64_C(0x000fffffffff0000);
		if((property&property_address)==gic->lpi_props_dma&&(pending&pending_address)==gic->lpi_pending_dma[index])return 0;
		mmio_write32((uint8_t*)rdist+GICR_CTLR,control&~GICR_CTLR_ENABLE_LPIS);
		mem_barrier();
		int error=gic_v3_wait_rdist(rdist,GICR_CTLR,GICR_CTLR_RWP,false);
		if(error)return error;
		if(mmio_read32((uint8_t*)rdist+GICR_CTLR)&GICR_CTLR_ENABLE_LPIS)return EBUSY;
	}
	mmio_write64((uint8_t*)rdist+GICR_PROPBASER,prop);
	mmio_write64((uint8_t*)rdist+GICR_PENDBASER,pend);
	mem_barrier();
	mmio_write32((uint8_t*)rdist+GICR_CTLR,
		mmio_read32((uint8_t*)rdist+GICR_CTLR)|GICR_CTLR_ENABLE_LPIS);
	return gic_v3_wait_rdist(rdist,GICR_CTLR,GICR_CTLR_RWP,false);
}

static void gic_v3_init_cpu(irq_chip*chip){
	gic_v3*gic=chip->data;
	cpu*current=cpu_get_current();
	void*rdist=gic_v3_current_rdist(gic,NULL);
	void*sgi;
	uint32_t value;
	if(!rdist)return;
	value=mmio_read32((uint8_t*)rdist+GICR_WAKER)&~GICR_WAKER_SLEEP;
	mmio_write32((uint8_t*)rdist+GICR_WAKER,value);
	if(gic_v3_wait_rdist(rdist,GICR_WAKER,GICR_WAKER_ASLEEP,false)!=0)return;
	sgi=(uint8_t*)rdist+GICR_SGI_BASE;
	mmio_write32((uint8_t*)sgi+GICD_IGROUPR,UINT32_MAX);
	mmio_write32((uint8_t*)sgi+GICD_ICACTIVER,UINT32_MAX);
	mmio_write32((uint8_t*)sgi+GICD_ICENABLER,UINT32_MAX);
	mmio_write32((uint8_t*)sgi+GICD_ICPENDR,UINT32_MAX);
	for(unsigned i=0;i<IRQ_SPI_BASE;i+=4)
		mmio_write32((uint8_t*)sgi+GICD_IPRIORITYR+i,0xa0a0a0a0U);
	for(unsigned i=0;i<gic->eppis;i+=32){
		mmio_write32((uint8_t*)sgi+GICD_IGROUPRNE+(i/32)*4,UINT32_MAX);
		mmio_write32((uint8_t*)sgi+GICD_ICACTIVERNE+(i/32)*4,UINT32_MAX);
		mmio_write32((uint8_t*)sgi+GICD_ICENABLERNE+(i/32)*4,UINT32_MAX);
		mmio_write32((uint8_t*)sgi+GICD_ICPENDRNE+(i/32)*4,UINT32_MAX);
	}
	for(unsigned i=0;i<gic->eppis;i+=4)
		mmio_write32((uint8_t*)sgi+GICD_IPRIORITYRNE+i,0xa0a0a0a0U);
	uint64_t sre=gicv3_read_sre();
	gicv3_write_sre(sre|1U);
	gicv3_isb();
	if(!(gicv3_read_sre()&1U))return;
	gicv3_write_pmr(GIC_PRIORITY_MASK);
	gicv3_write_bpr1(0);
	gicv3_write_ctlr(gicv3_read_ctlr()&~BIT(1));
	gicv3_write_grpen1(1);
	gicv3_isb();
	(void)gic_v3_lpi_init_cpu(gic);
	if(current)gic_its_cpu_init(gic,(unsigned)current->index);
}

static int gic_v3_domain_map(irq_domain*domain,irq_data*data){
	gic_v3*gic=domain->host_data;
	bool valid=data->hwirq<gic->common.lines||
		(data->hwirq>=GIC_EPPI_BASE&&data->hwirq<GIC_EPPI_BASE+gic->eppis)||
		(data->hwirq>=GIC_ESPI_BASE&&data->hwirq<GIC_ESPI_BASE+gic->espis)||
		(gic->lpis&&data->hwirq>=IRQ_LPI_BASE&&data->hwirq<IRQ_COUNT);
	if(!valid)return ERANGE;
	data->chip=&gic->chip,data->chip_data=gic;
	if(data->hwirq<IRQ_SPI_BASE||
	   (data->hwirq>=GIC_EPPI_BASE&&data->hwirq<GIC_EPPI_BASE+gic->eppis))
		data->flags|=IRQ_DATA_PER_CPU;
	return 0;
}

static const irq_domain_ops gic_v3_domain_ops={
	.translate=gic_irq_domain_translate,
	.map=gic_v3_domain_map,
};

irq_domain*gic_v3_irq_domain(gic_v3*gic){return gic?gic->domain:NULL;}
unsigned gic_v3_lpi_id_bits(gic_v3*gic){return gic?gic->lpi_id_bits:0;}

int gic_v3_collection_target(
	gic_v3*gic,unsigned index,bool physical,uint64_t*target
){
	void*rdist;
	uint64_t phys,typer;
	if(unlikely(!gic||!target))return EINVAL;
	if(!(rdist=gic_v3_rdist_for_cpu(gic,index,&phys)))return ENODEV;
	typer=mmio_read64((uint8_t*)rdist+GICR_TYPER);
	*target=physical?phys:((typer>>8)&0xffffULL)<<16;
	return 0;
}

int gic_v3_lpi_set_enabled(gic_v3*gic,uint32_t intid,bool enabled){
	uintn_t flags;
	uint8_t value;
	unsigned offset;
	if(unlikely(!gic||!gic->lpi_ready||intid<IRQ_LPI_BASE||
	   intid>=BIT(gic->lpi_id_bits)))return EINVAL;
	/* The property table starts at the architected LPI base (8192). */
	offset=intid-IRQ_LPI_BASE;
	flags=spinlock_lock_irqsave(&gic->lpi_lock);
	value=gic->lpi_props[offset];
	if(enabled)value|=GIC_LPI_ENABLED;else value&=~GIC_LPI_ENABLED;
	gic->lpi_props[offset]=value;
	dma_sync_single_for_device(
		gic->dev,gic->lpi_props_dma+offset,1,DMA_TO_DEVICE
	);
	spinlock_unlock_irqrestore(&gic->lpi_lock,flags);
	return 0;
}

int gic_v3_lpi_prepare(gic_v3*gic){
	size_t prop_size,pend_size,count=ARRAYLEN(cpus_virt_map);
	if(unlikely(!gic||!gic->lpis))return ENOTSUP;
	if(gic->lpi_ready)return 0;
	prop_size=round_up(BIT(gic->lpi_id_bits),GIC_LPI_TABLE_ALIGN);
	pend_size=round_up(BIT(gic->lpi_id_bits)/8,GIC_LPI_TABLE_ALIGN);
	if(!(gic->lpi_pending=zalloc(count*sizeof(*gic->lpi_pending)))||
	   !(gic->lpi_pending_dma=zalloc(count*sizeof(*gic->lpi_pending_dma))))
		goto nomem;
	/* Both redistributor tables require a 64 KiB aligned physical base. */
	if(!(gic->lpi_props=mm_mem_alloc_align(
		GIC_LPI_TABLE_ALIGN,prop_size)))goto nomem;
	gic->lpi_props_dma=mm_virt_to_phys((uintn_t)gic->lpi_props);
	if(gic->lpi_props_dma==UINTN_MAX)goto nomem;
	memset(gic->lpi_props,GIC_PRIORITY|GIC_LPI_GROUP1,prop_size);
	dma_sync_single_for_device(
		gic->dev,gic->lpi_props_dma,prop_size,DMA_TO_DEVICE
	);
	for(unsigned i=0;i<count;i++)if(cpus_virt_map[i]){
		if(!(gic->lpi_pending[i]=mm_mem_alloc_align(
			GIC_LPI_TABLE_ALIGN,pend_size)))goto nomem;
		gic->lpi_pending_dma[i]=mm_virt_to_phys(
			(uintn_t)gic->lpi_pending[i]
		);
		if(gic->lpi_pending_dma[i]==UINTN_MAX)goto nomem;
		memzero(gic->lpi_pending[i],pend_size);
		dma_sync_single_for_device(
			gic->dev,gic->lpi_pending_dma[i],pend_size,DMA_TO_DEVICE
		);
	}
	gic->lpi_ready=true;
	return gic_v3_lpi_init_cpu(gic);

nomem:
	if(gic->lpi_pending)for(unsigned i=0;i<count;i++)
		if(gic->lpi_pending[i])dma_free_coherent(
			gic->dev,pend_size,gic->lpi_pending[i],gic->lpi_pending_dma[i]
		);
	if(gic->lpi_props)dma_free_coherent(
		gic->dev,prop_size,gic->lpi_props,gic->lpi_props_dma
	);
	free(gic->lpi_pending_dma),free(gic->lpi_pending);
	gic->lpi_pending_dma=NULL,gic->lpi_pending=NULL,gic->lpi_props=NULL;
	return ENOMEM;
}

static unsigned gic_v3_eppi_count(gic_v3*gic){
	unsigned count=64;
	bool found=false;
	for(device_mem*region=gic->redists;region;region=region->next){
		uint64_t offset=0;
		while(offset+GICR_FRAME_SIZE<=region->length){
			void*base=(void*)(uintn_t)(region->base+offset);
			uint64_t typer=mmio_read64((uint8_t*)base+GICR_TYPER);
			unsigned field=(unsigned)(typer>>27)&0x1fU;
			unsigned ppis=16+(field==1||field==2?field*32:0);
			count=MIN(count,ppis-16),found=true;
			if(typer&GICR_TYPER_LAST)break;
			offset+=gic->redist_stride?:
				((typer&GICR_TYPER_VLPIS)?GICR_VLPI_FRAME_SIZE:GICR_FRAME_SIZE);
		}
	}
	return found?count:0;
}

static int gic_v3_probe(device*dev){
	gic_v3*gic;
	device_mem*dist;
	cpu*boot=cpu_get_current();
	uint32_t typer,pidr2;
	uint64_t stride;
	uint64_t domain_max;
	int r;
	if(unlikely(!dev||!(gic=dev->data)||(dist=dev->res)==NULL||!dist->next))return EINVAL;
	if(dist->length<0x10000)return ERANGE;
	gic->dev=dev,gic->common.dist=(void*)(uintn_t)dist->base;
	gic->common.version=3,gic->redists=dist->next;
	spinlock_init(&gic->common.lock),spinlock_init(&gic->lpi_lock);
	pidr2=gicd_read32(&gic->common,GICD_PIDR2)&GICD_PIDR2_ARCH_MASK;
	if(pidr2!=GICD_PIDR2_ARCH_V3&&pidr2!=GICD_PIDR2_ARCH_V4)return ENODEV;
	typer=gicd_read32(&gic->common,GICD_TYPER);
	gic->common.lines=MIN(((typer&0x1fU)+1U)*32U,GIC_INTID_SPURIOUS);
	gic->lpis=(typer&GICD_TYPER_LPIS)!=0;
	gic->lpi_id_bits=MIN(((typer>>19)&0x1fU)+1U,14U);
	if(gic->lpi_id_bits<14)gic->lpis=false;
	gic->espis=(typer&GICD_TYPER_ESPI)?((((typer>>27)&0x1fU)+1U)*32U):0;
	if(of_read_u64(&dev->of,"redistributor-stride",&stride)==0)
		gic->redist_stride=stride;
	gic->eppis=gic_v3_eppi_count(gic);
	if(!gic_v3_current_rdist(gic,NULL))return ENODEV;
	domain_max=gic->lpis?IRQ_COUNT:MAX(gic->common.lines,GIC_ESPI_BASE+gic->espis);
	gic->chip=(irq_chip){
		.name=pidr2==GICD_PIDR2_ARCH_V4?"gic-v4":"gic-v3",.data=gic,
		.ack=gic_v3_ack,.irq_to_hwirq=gic_v3_hwirq,.eoi=gic_v3_eoi,
		.enable=gic_v3_enable,.disable=gic_v3_disable,.set_type=gic_v3_set_type,
		.set_affinity=gic_v3_set_affinity,.send_ipi=gic_v3_send_ipi,
		.init_cpu=gic_v3_init_cpu,
	};
	gic->domain=irq_domain_create(
		gic->chip.name,of_node_get_fdt(&dev->of),dev->of.node,
		domain_max,&gic->chip,
		&gic_v3_domain_ops,gic,NULL,IRQ_DOMAIN_IDENTITY
	);
	if(!gic->domain)return errno?:ENOMEM;
	gic_dist_config(&gic->common,false);
	for(unsigned i=IRQ_SPI_BASE;i<gic->common.lines;i+=32)
		gicd_write32(&gic->common,GICD_IGROUPR+(i/32)*4,UINT32_MAX);
	for(unsigned i=0;i<gic->espis;i+=32){
		gicd_write32(&gic->common,GICD_IGROUPRNE+(i/32)*4,UINT32_MAX);
		gicd_write32(&gic->common,GICD_ICACTIVERNE+(i/32)*4,UINT32_MAX);
		gicd_write32(&gic->common,GICD_ICENABLERNE+(i/32)*4,UINT32_MAX);
		gicd_write32(&gic->common,GICD_ICPENDRNE+(i/32)*4,UINT32_MAX);
	}
	for(unsigned i=0;i<gic->espis;i+=4)
		gicd_write32(&gic->common,GICD_IPRIORITYRNE+i,0xa0a0a0a0U);
	if(boot)for(unsigned i=IRQ_SPI_BASE;i<gic->common.lines;i++)
		gicd_write64(&gic->common,GICD_IROUTER+i*8,
			boot->cpu_id&0xff00ffffffULL);
	gicd_write32(&gic->common,GICD_CTLR,
		GICD_CTLR_ARE_NS|GICD_CTLR_ENABLE_G1|GICD_CTLR_ENABLE_G1A);
	if((r=gic_wait_rwp(&gic->common,1000000))!=0)goto fail_domain;
	if((r=irq_domain_create_mappings(gic->domain,0,gic->common.lines))!=0)
		goto fail_domain;
	if(gic->espis&&(r=irq_domain_create_mappings(
		gic->domain,GIC_ESPI_BASE,gic->espis))!=0)goto fail_mappings;
	if(gic->eppis&&(r=irq_domain_create_mappings(
		gic->domain,GIC_EPPI_BASE,gic->eppis))!=0)goto fail_mappings;
	if((r=irq_set_primary_domain(gic->domain))!=0)goto fail_mappings;
	irq_init_cpu();
	if((typer&GICD_TYPER_MBIS)&&
	   (r=gic_v3_mbi_init(dev,gic->domain))!=0)
		dev_warn(dev,"cannot initialize message based interrupts: %s",strerror(r));
	dev_info(dev,"%s with %u SPIs, %u EPPIs%s%s",gic->chip.name,
		gic->common.lines-IRQ_SPI_BASE,gic->eppis,
		gic->espis?" and extended SPIs":"",gic->lpis?", LPI capable":"");
	return 0;

fail_mappings:
	(void)irq_domain_dispose_mappings(gic->domain);
fail_domain:
	gicd_write32(&gic->common,GICD_CTLR,0);
	(void)gic_wait_rwp(&gic->common,1000000);
	(void)irq_domain_remove(gic->domain);
	gic->domain=NULL;
	return r;
}

#else

struct gic_v3{unsigned unused;};
static int gic_v3_probe(device*dev){(void)dev;return ENOTSUP;}
int gic_v3_lpi_prepare(gic_v3*gic){(void)gic;return ENOTSUP;}
int gic_v3_lpi_set_enabled(gic_v3*gic,uint32_t intid,bool enabled){
	(void)gic,(void)intid,(void)enabled;return ENOTSUP;
}
int gic_v3_collection_target(gic_v3*gic,unsigned cpu_index,bool physical,
	uint64_t*target){
	(void)gic,(void)cpu_index,(void)physical,(void)target;return ENOTSUP;
}
irq_domain*gic_v3_irq_domain(gic_v3*gic){(void)gic;return NULL;}
unsigned gic_v3_lpi_id_bits(gic_v3*gic){(void)gic;return 0;}

#endif

static const char gic_v3_name[]="ARM GICv3/v4";
static const of_match gic_v3_of_match[]={
	{"arm,gic-v3",gic_v3_name},
	{NULL,NULL},
};

static driver gic_v3_driver={
	.id="arm-gic-v3",.name="ARM Generic Interrupt Controller v3/v4",
	.type=DRIVER_INTC,
#if defined(__aarch64__)
	.data_size=sizeof(gic_v3),
#endif
	.probe=gic_v3_probe,.of=(of_match*)gic_v3_of_match,
	.features={.mmio=true,.early=true,.translatable=true},
};

REGISTER_DRIVER(gic_v3_driver);

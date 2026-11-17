#define TAG "gic-v3"
#include"gic-v3-internal.h"
#include<kernel/core/kexec.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/fault.h>
#include<kernel/core/of-tree.h>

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

static void gicv3_isb(void){
	__asm__ volatile("isb":::"memory");
}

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

bool gic_v3_cpu_redistributor(gic_v3*gic,unsigned index,uint64_t*phys){
	return gic&&gic_v3_rdist_for_cpu(gic,index,phys)!=NULL;
}

void*gic_v3_current_rdist(gic_v3*gic,uint64_t*phys){
	cpu*current=cpu_get_current();
	if(current)
		return gic_v3_rdist_for_cpu(gic,(unsigned)current->index,phys);
	return NULL;
}

static int gic_v3_wait_rdist(void*rdist,unsigned offset,unsigned mask,bool set){
	for(unsigned timeout=0;timeout<1000000;timeout++){
		bool value=(mmio_read32((uint8_t*)rdist+offset)&mask)!=0;
		if(value==set)return 0;
		mem_barrier();
	}
	return ETIMEDOUT;
}

static void*gic_v3_irq_base(
	gic_v3*gic,uint64_t hwirq,unsigned*offset,
	unsigned standard,unsigned extended,unsigned irqs_per_register
){
	unsigned register_offset=standard,frame_offset=0;
	uint64_t index;
	void*base;
	if(unlikely(!gic||!offset||!irqs_per_register))return NULL;
	if(hwirq<IRQ_SPI_BASE){
		base=gic_v3_current_rdist(gic,NULL);
		frame_offset=GICR_SGI_BASE;
		index=hwirq;
	}else if(hwirq<GIC_INTID_SPURIOUS){
		base=gic->common.dist;
		index=hwirq;
	}else if(hwirq>=GIC_EPPI_BASE&&hwirq<GIC_EPPI_BASE+gic->eppis){
		base=gic_v3_current_rdist(gic,NULL);
		frame_offset=GICR_SGI_BASE;
		index=hwirq-GIC_EPPI_BASE+IRQ_SPI_BASE;
	}else if(hwirq>=GIC_ESPI_BASE&&hwirq<GIC_ESPI_BASE+gic->espis){
		base=gic->common.dist;
		register_offset=extended;
		index=hwirq-GIC_ESPI_BASE;
	}else return NULL;
	if(!base)return NULL;
	*offset=frame_offset+register_offset+(unsigned)(index/irqs_per_register)*4U;
	return base;
}

uint64_t gic_v3_ack(irq_chip*chip){
	(void)chip;
	return gicv3_read_iar();
}

uint64_t gic_v3_hwirq(irq_chip*chip,uint64_t token){
	uint64_t intid=token&0xffffffU;
	(void)chip;
	return intid>=1020&&intid<=1023?UINT64_MAX:intid;
}

void gic_v3_eoi(irq_data*data,uint64_t token){
	(void)data;
	gicv3_write_eoir(token);
	gicv3_isb();
}

void gic_v3_enable(irq_data*data){
	gic_v3*gic=data->chip_data;
	unsigned offset;
	void*base;
	if(data->hwirq>=IRQ_LPI_BASE){
		(void)gic_v3_lpi_set_enabled(gic,(uint32_t)data->hwirq,true);
		return;
	}
	base=gic_v3_irq_base(gic,data->hwirq,&offset,GICD_ISENABLER,GICD_ISENABLERNE,32U);
	if(base)mmio_write32((uint8_t*)base+offset,BIT((unsigned)data->hwirq%32));
}

void gic_v3_disable(irq_data*data){
	gic_v3*gic=data->chip_data;
	unsigned offset;
	void*base;
	if(data->hwirq>=IRQ_LPI_BASE){
		(void)gic_v3_lpi_set_enabled(gic,(uint32_t)data->hwirq,false);
		return;
	}
	base=gic_v3_irq_base(gic,data->hwirq,&offset,GICD_ICENABLER,GICD_ICENABLERNE,32U);
	if(base)mmio_write32((uint8_t*)base+offset,BIT((unsigned)data->hwirq%32));
}

int gic_v3_get_state(irq_data*data,irqchip_irq_state which,bool*state){
	gic_v3*gic;
	unsigned offset,standard,extended;
	if(!data||!state||!(gic=data->chip_data))return EINVAL;
	if(data->hwirq>=1020U&&data->hwirq<=GIC_INTID_SPURIOUS)return EINVAL;
	if(data->hwirq>=IRQ_LPI_BASE)return ENOTSUP;
	switch(which){
		case IRQCHIP_STATE_MASKED:standard=GICD_ISENABLER,extended=GICD_ISENABLERNE;break;
		case IRQCHIP_STATE_PENDING:standard=GICD_ISPENDR,extended=GICD_ISPENDRNE;break;
		case IRQCHIP_STATE_ACTIVE:standard=GICD_ISACTIVER,extended=GICD_ISACTIVERNE;break;
		default:return ENOTSUP;
	}
	void*base=gic_v3_irq_base(gic,data->hwirq,&offset,standard,extended,32U);
	if(!base)return EINVAL;
	*state=!!(mmio_read32((uint8_t*)base+offset)&BIT((unsigned)data->hwirq%32));
	if(which==IRQCHIP_STATE_MASKED)*state=!*state;
	return 0;
}

int gic_v3_set_state(irq_data*data,irqchip_irq_state which,bool state){
	gic_v3*gic=data->chip_data;
	if(which!=IRQCHIP_STATE_MASKED||data->hwirq>=IRQ_LPI_BASE)return ENOTSUP;
	if(state)gic_v3_disable(data);else gic_v3_enable(data);
	mem_barrier();
	int result;
	if(data->flags&IRQ_DATA_PER_CPU){
		void*rdist=gic_v3_current_rdist(gic,NULL);
		if(!rdist)return ENODEV;
		result=gic_v3_wait_rdist(rdist,GICR_CTLR,GICR_CTLR_RWP,false);
	}else result=gic_wait_rwp(&gic->common,1000000);
	if(result)return result;
	bool masked;
	result=gic_v3_get_state(data,which,&masked);
	if(result)return result;
	return masked==state?0:EIO;
}

int gic_v3_set_type(irq_data*data,irq_type type){
	gic_v3*gic=data->chip_data;
	void*base;
	uint32_t value,mask;
	unsigned offset,shift;
	uintn_t flags;
	bool per_cpu;
	per_cpu=data->hwirq<IRQ_SPI_BASE||
		(data->hwirq>=GIC_EPPI_BASE&&data->hwirq<GIC_EPPI_BASE+gic->eppis);
	if(data->hwirq>=IRQ_LPI_BASE)
		return type==IRQ_TYPE_EDGE_RISING?0:ENOTSUP;
	if(data->hwirq<16)return type==IRQ_TYPE_EDGE_RISING?0:EINVAL;
	if(per_cpu){
		if(type==IRQ_TYPE_EDGE_FALLING||type==IRQ_TYPE_EDGE_BOTH)type=IRQ_TYPE_EDGE_RISING;
		else if(type==IRQ_TYPE_LEVEL_LOW)type=IRQ_TYPE_LEVEL_HIGH;
	}else if(type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_LEVEL_HIGH)return ENOTSUP;
	base=gic_v3_irq_base(gic,data->hwirq,&offset,GICD_ICFGR,GICD_ICFGRNE,16U);
	if(!base)return EINVAL;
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
		if((mask&BIT(i))&&cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)return cpus_virt_map[i];
	return NULL;
}

int gic_v3_set_affinity(irq_data*data,uint64_t cpu_mask){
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

int gic_v3_send_ipi(irq_chip*chip,unsigned sgi,uint64_t cpu_mask){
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
	if(!current)return ENODEV;
	index=(unsigned)current->index;
	if(index>=ARRAYLEN(cpus_virt_map))return ENODEV;
	rdist=gic_v3_rdist_for_cpu(gic,index,NULL);
	if(!rdist||!(mmio_read64((uint8_t*)rdist+GICR_TYPER)&GICR_TYPER_PLPIS))return ENOTSUP;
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
	/* Like Linux, keep tables of LPIs that cannot be disabled across handoff. */
	if(!(mmio_read32((uint8_t*)rdist+GICR_CTLR)&GICR_CTLR_CES)){
		uint64_t prop_size=round_up(BIT(gic->lpi_id_bits),GIC_LPI_TABLE_ALIGN);
		uint64_t pend_size=round_up(BIT(gic->lpi_id_bits)/8,GIC_LPI_TABLE_ALIGN);
		int error=kexec_reserve_physical(gic->lpi_props_dma,prop_size);
		if(!error)error=kexec_reserve_physical(gic->lpi_pending_dma[index],pend_size);
		if(error)return error;
	}
	mmio_write32((uint8_t*)rdist+GICR_CTLR,mmio_read32((uint8_t*)rdist+GICR_CTLR)|GICR_CTLR_ENABLE_LPIS);
	return gic_v3_wait_rdist(rdist,GICR_CTLR,GICR_CTLR_RWP,false);
}

int gic_v3_init_rdist(gic_v3*gic,void*rdist){
	void*sgi;
	int result;
	uint32_t value=mmio_read32((uint8_t*)rdist+GICR_WAKER)&~GICR_WAKER_SLEEP;
	mmio_write32((uint8_t*)rdist+GICR_WAKER,value);
	result=gic_v3_wait_rdist(rdist,GICR_WAKER,GICR_WAKER_ASLEEP,false);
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
	return result;
}

void gic_v3_init_cpu(irq_chip*chip){
	gic_v3*gic=chip->data;
	cpu*current=cpu_get_current();
	void*rdist=gic_v3_current_rdist(gic,NULL);
	uint64_t sre;
	if(!rdist)return;
	if(gic_v3_init_rdist(gic,rdist)==ETIMEDOUT)
		log_warn("CPU %u redistributor wake timed out; continuing GIC initialization",
			current?(unsigned)current->index:UINT_MAX);
	sre=gicv3_read_sre();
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
	bool per_cpu;
	bool valid=data->hwirq<gic->common.lines||
		(data->hwirq>=GIC_EPPI_BASE&&data->hwirq<GIC_EPPI_BASE+gic->eppis)||
		(data->hwirq>=GIC_ESPI_BASE&&data->hwirq<GIC_ESPI_BASE+gic->espis)||
		(gic->lpis&&data->hwirq>=IRQ_LPI_BASE&&data->hwirq<IRQ_COUNT);
	if(!valid)return ERANGE;
	data->chip=&gic->chip,data->chip_data=gic;
	per_cpu=data->hwirq<IRQ_SPI_BASE||(data->hwirq>=GIC_EPPI_BASE&&data->hwirq<GIC_EPPI_BASE+gic->eppis);
	if(per_cpu)data->flags|=IRQ_DATA_PER_CPU;
	return 0;
}

static int gic_v3_get_affinity(irq_domain*domain,const irq_fwspec*spec,cpumask_t*mask){
	gic_v3*gic=domain->host_data;
	of_node controller=gic->dev->of;
	of_node partitions,partition,parent,target;
	int count,r;
	if(spec->param_count!=4||!spec->param[3]||
	   (spec->param[0]!=1&&spec->param[0]!=3))return ENOTSUP;
	if((r=of_get_child_by_name(&controller,"ppi-partitions",&partitions))!=0)return r;
	if((r=of_find_node_by_phandle(&controller,spec->param[3],&partition))!=0)return r;
	if((r=of_get_parent(&partition,&parent))!=0)return r;
	if(!of_node_equal(&parent,&partitions))return EINVAL;
	count=of_count_u32(&partition,"affinity");
	if(count<=0)return EINVAL;
	cpumask_zero(mask);
	for(int index=0;index<count;index++){
		uint32_t phandle;
		unsigned cpu_index;
		if(of_read_u32_index(&partition,"affinity",index,&phandle)<0)return EINVAL;
		if((r=of_find_node_by_phandle(&controller,phandle,&target))!=0)return r;
		for(cpu_index=0;cpu_index<CPU_MAX_COUNT;cpu_index++)
			if(cpus_virt_map[cpu_index]&&of_node_equal(&cpus_virt_map[cpu_index]->of,&target))break;
		if(cpu_index==CPU_MAX_COUNT)return EPROBE_DEFER;
		cpumask_set(mask,cpu_index);
	}
	return 0;
}

const irq_domain_ops gic_v3_domain_ops={
	.translate=gic_irq_domain_translate,
	.get_affinity=gic_v3_get_affinity,
	.map=gic_v3_domain_map,
};

irq_domain*gic_v3_irq_domain(gic_v3*gic){
	return gic?gic->domain:NULL;
}

unsigned gic_v3_lpi_id_bits(gic_v3*gic){
	return gic?gic->lpi_id_bits:0;
}

int gic_v3_collection_target(gic_v3*gic,unsigned index,bool physical,uint64_t*target){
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
	if(unlikely(!gic||!gic->lpi_ready||intid<IRQ_LPI_BASE||intid>=BIT(gic->lpi_id_bits)))return EINVAL;
	/* The property table starts at the architected LPI base (8192). */
	offset=intid-IRQ_LPI_BASE;
	flags=spinlock_lock_irqsave(&gic->lpi_lock);
	value=gic->lpi_props[offset];
	if(enabled)value|=GIC_LPI_ENABLED;else value&=~GIC_LPI_ENABLED;
	gic->lpi_props[offset]=value;
	if(gic->lpi_props_external)cache_wb_data(gic->lpi_props+offset,1);
	else dma_sync_single_for_device(gic->dev,gic->lpi_props_dma+offset,1,DMA_TO_DEVICE);
	spinlock_unlock_irqrestore(&gic->lpi_lock,flags);
	return 0;
}

static bool gic_lpi_reserved(uint64_t base,size_t size){
	memory_map map;
	uint64_t cursor=base,end;
	if(!size||base>UINT64_MAX-size)return false;
	end=base+size;
	for(size_t i=0;mm_get_phy_map_item(&map,MEM_UNKNOWN,i);i++){
		if(map.base>cursor)return false;
		if(cursor-map.base>=map.size)continue;
		if(map.type!=MEM_FIRMWARE&&map.type!=MEM_RESERVED)return false;
		if(map.size-(cursor-map.base)>=end-cursor)return true;
		cursor=map.base+map.size;
	}
	return false;
}

int gic_v3_lpi_prepare(gic_v3*gic){
	size_t prop_size,pend_size,count=ARRAYLEN(cpus_virt_map);
	void*rdist;
	uint64_t property=0;
	int r=ENOMEM;
	if(unlikely(!gic||!gic->lpis))return ENOTSUP;
	if(gic->lpi_ready)return 0;
	prop_size=round_up(BIT(gic->lpi_id_bits),GIC_LPI_TABLE_ALIGN);
	pend_size=round_up(BIT(gic->lpi_id_bits)/8,GIC_LPI_TABLE_ALIGN);
	gic->lpi_pending=zalloc(count*sizeof(*gic->lpi_pending));
	gic->lpi_pending_dma=zalloc(count*sizeof(*gic->lpi_pending_dma));
	gic->lpi_pending_external=zalloc(count*sizeof(*gic->lpi_pending_external));
	if(!gic->lpi_pending||!gic->lpi_pending_dma||!gic->lpi_pending_external)goto fail;
	/* Both redistributor tables require a 64 KiB aligned physical base. */
	rdist=gic_v3_current_rdist(gic,NULL);
	/* Some redistributors keep EnableLPIs set; reuse only reserved tables. */
	if(rdist&&(mmio_read32((uint8_t*)rdist+GICR_CTLR)&GICR_CTLR_ENABLE_LPIS)){
		unsigned bits;
		property=mmio_read64((uint8_t*)rdist+GICR_PROPBASER);
		bits=(property&0x1fU)+1;
		uint64_t address=property&UINT64_C(0x000ffffffffff000);
		if(bits>=gic->lpi_id_bits&&bits<=16&&gic_lpi_reserved(address,prop_size)){
			gic->lpi_props=vmap_phys(address,prop_size,MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW});
			if(!gic->lpi_props)goto fail;
			gic->lpi_props_dma=address;
			gic->lpi_props_external=true;
		}
	}
	if(!gic->lpi_props){
		gic->lpi_props=mm_mem_alloc_align(GIC_LPI_TABLE_ALIGN,prop_size);
		if(!gic->lpi_props)goto fail;
		gic->lpi_props_dma=mm_virt_to_phys((uintn_t)gic->lpi_props);
		if(gic->lpi_props_dma==UINTN_MAX)goto fail;
	}
	memset(gic->lpi_props,GIC_PRIORITY|GIC_LPI_GROUP1,prop_size);
	if(gic->lpi_props_external)cache_wb_data(gic->lpi_props,prop_size);
	else dma_sync_single_for_device(gic->dev,gic->lpi_props_dma,prop_size,DMA_TO_DEVICE);
	for(unsigned i=0;i<count;i++)if(cpus_virt_map[i]){
		rdist=gic_v3_rdist_for_cpu(gic,i,NULL);
		if(gic->lpi_props_external&&rdist&&(mmio_read32((uint8_t*)rdist+GICR_CTLR)&GICR_CTLR_ENABLE_LPIS)){
			uint64_t current=mmio_read64((uint8_t*)rdist+GICR_PROPBASER);
			uint64_t pending=mmio_read64((uint8_t*)rdist+GICR_PENDBASER)&UINT64_C(0x000fffffffff0000);
			if((current&UINT64_C(0x000ffffffffff01f))!=(property&UINT64_C(0x000ffffffffff01f))||!gic_lpi_reserved(pending,pend_size)){
				r=EINVAL;
				goto fail;
			}
			gic->lpi_pending[i]=vmap_phys(pending,pend_size,MEM_KERNEL,(memory_map_flags){.num=MEM_FLAG_RW});
			if(!gic->lpi_pending[i])goto fail;
			gic->lpi_pending_dma[i]=pending;
			gic->lpi_pending_external[i]=true;
			if((r=kexec_reserve_physical(pending,pend_size))!=0)goto fail;
			continue;
		}
		gic->lpi_pending[i]=mm_mem_alloc_align(GIC_LPI_TABLE_ALIGN,pend_size);
		if(!gic->lpi_pending[i])goto fail;
		gic->lpi_pending_dma[i]=mm_virt_to_phys((uintn_t)gic->lpi_pending[i]);
		if(gic->lpi_pending_dma[i]==UINTN_MAX)goto fail;
		memzero(gic->lpi_pending[i],pend_size);
		dma_sync_single_for_device(gic->dev,gic->lpi_pending_dma[i],pend_size,DMA_TO_DEVICE);
	}
	if(gic->lpi_props_external){
		if((r=kexec_reserve_physical(gic->lpi_props_dma,prop_size))!=0)goto fail;
		dev_info(gic->dev,"using reserved LPI tables from firmware");
	}
	gic->lpi_ready=true;
	return gic_v3_lpi_init_cpu(gic);

fail:
	if(gic->lpi_pending)for(unsigned i=0;i<count;i++)
		if(gic->lpi_pending[i]){
			if(gic->lpi_pending_external[i])vfree(gic->lpi_pending[i]);
			else dma_free_coherent(gic->dev,pend_size,gic->lpi_pending[i],gic->lpi_pending_dma[i]);
		}
	if(gic->lpi_props){
		if(gic->lpi_props_external)vfree(gic->lpi_props);
		else dma_free_coherent(gic->dev,prop_size,gic->lpi_props,gic->lpi_props_dma);
	}
	free(gic->lpi_pending_external),gic->lpi_pending_external=NULL;
	free(gic->lpi_pending_dma),free(gic->lpi_pending);
	gic->lpi_pending_dma=NULL,gic->lpi_pending=NULL,gic->lpi_props=NULL;
	gic->lpi_props_external=false;
	return r?:ENOMEM;
}

unsigned gic_v3_eppi_count(gic_v3*gic){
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

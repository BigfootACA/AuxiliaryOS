/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"gic-v3-retirement-private.h"

static int wait32(void*base,unsigned offset,uint32_t mask,uint32_t expected){
	for(unsigned i=0;i<GIC_RETIRE_POLL_LIMIT;i++){
		if((mmio_read32((uint8_t*)base+offset)&mask)==expected)return 0;
		mem_barrier();
	}
	return ETIMEDOUT;
}

int gic_v3_retirement_drain(const gic_v3_retirement*context){
	if(!context)return EINVAL;
	for(unsigned index=0;index<context->its_count;index++){
		void*base=context->its_bases[index];
		uint64_t cbaser=mmio_read64((uint8_t*)base+GITS_CBASER);
		uint64_t mask=((cbaser&0xff)+1)*4096-1;
		uint64_t target=mmio_read64((uint8_t*)base+GITS_CWRITER)&mask;
		bool complete=false;
		for(unsigned i=0;i<GIC_RETIRE_POLL_LIMIT;i++){
			uint64_t reader=mmio_read64((uint8_t*)base+GITS_CREADR);
			if(reader&GIC_RETIRE_CMD_STALLED)return EIO;
			if((reader&mask)==target){
				complete=true;
				break;
			}
			mem_barrier();
		}
		if(!complete)return ETIMEDOUT;
	}
	return 0;
}

/* Like Linux, make any resident vPE non-resident before its tables go away. */
static int retire_vpe(void*base)
{
	void *vlpi = (uint8_t *)base + GICR_VLPI_BASE;
	uint64_t pending = mmio_read64((uint8_t *)vlpi + GICR_VPENDBASER);

	if (!(pending & GICR_VPENDBASER_VALID))
		return 0;
	mmio_write64((uint8_t *)vlpi + GICR_VPENDBASER, pending & ~GICR_VPENDBASER_VALID);
	mem_barrier();
	for (unsigned int i = 0; i < GIC_RETIRE_POLL_LIMIT; i++) {
		if (!(mmio_read64((uint8_t *)vlpi + GICR_VPENDBASER) & GICR_VPENDBASER_DIRTY)) {
			mmio_write64((uint8_t *)vlpi + GICR_VPENDBASER, 0);
			mmio_write64((uint8_t *)vlpi + GICR_VPROPBASER, 0);
			return 0;
		}
		mem_barrier();
	}
	return EAGAIN;
}

int gic_v3_retirement_stop_memory(gic_v3_retirement*context){
	if(!context||context->memory_stopped)return EINVAL;
	int error=gic_v3_retirement_drain(context);
	if(error)return error;
	for(unsigned i=0;i<context->its_count;i++){
		void*base=context->its_bases[i];
		mmio_write32((uint8_t*)base+GITS_CTLR,0);
		mem_barrier();
		if((error=wait32(base,GITS_CTLR,GITS_CTLR_ENABLE|GITS_CTLR_QUIESCENT,GITS_CTLR_QUIESCENT)))return error;
		mmio_write64((uint8_t*)base+GITS_CBASER,0);
		for(unsigned table=0;table<GITS_BASER_COUNT;table++){
			uint64_t value=mmio_read64((uint8_t*)base+GITS_BASER+table*8);
			mmio_write64((uint8_t*)base+GITS_BASER+table*8,value&~GITS_BASER_VALID);
			if(mmio_read64((uint8_t*)base+GITS_BASER+table*8)&GITS_BASER_VALID)return EIO;
		}
		if(mmio_read64((uint8_t*)base+GITS_CBASER)&GITS_BASER_VALID)return EIO;
	}
	for(unsigned i=0;i<context->redistributor_count;i++){
		void*base=context->redistributors[i];
		if(context->virtual_lpis[i]&&(error=retire_vpe(base)))return error;
		uint32_t value=mmio_read32((uint8_t*)base+GICR_CTLR);
		mmio_write32((uint8_t*)base+GICR_CTLR,value&~GICR_CTLR_ENABLE_LPIS);
		mem_barrier();
		if((error=wait32(base,GICR_CTLR,GICR_CTLR_RWP,0)))return error;
		/*
		 * Without CES EnableLPIs stays set. The ITS is off, so no new LPIs
		 * arrive; the tables stay live and must have been reserved for the
		 * next OS, which may reuse them as Linux does.
		 */
		if(mmio_read32((uint8_t*)base+GICR_CTLR)&GICR_CTLR_ENABLE_LPIS){
			uint64_t property=mmio_read64((uint8_t*)base+GICR_PROPBASER)&UINT64_C(0x000ffffffffff000);
			uint64_t pending=mmio_read64((uint8_t*)base+GICR_PENDBASER)&UINT64_C(0x000fffffffff0000);
			if(!kexec_physical_reserved(property)||!kexec_physical_reserved(pending))return EOPNOTSUPP;
			continue;
		}
		mmio_write64((uint8_t*)base+GICR_PROPBASER,0);
		mmio_write64((uint8_t*)base+GICR_PENDBASER,0);
	}
	mem_barrier();
	context->memory_stopped=true;
	return 0;
}

static void clear_lines(void*base,unsigned count,unsigned start,unsigned disable,unsigned pending,unsigned active){
	for(unsigned first=start;first<count;first+=32){
		unsigned offset=first/32*4;
		mmio_write32((uint8_t*)base+disable+offset,UINT32_MAX);
		mmio_write32((uint8_t*)base+pending+offset,UINT32_MAX);
		mmio_write32((uint8_t*)base+active+offset,UINT32_MAX);
	}
}

int gic_v3_retirement_stop_irqs(const irq_retirement_state*state){
	const gic_v3_retirement*context=state?state->context:NULL;
	if(!context||!context->memory_stopped)return EBUSY;
	uint64_t disabled=0;
	__asm__ volatile("msr ICC_IGRPEN1_EL1, %0\nmsr ICC_PMR_EL1, %0\nisb"::"r"(disabled):"memory");
	uint32_t control=mmio_read32((uint8_t*)context->dist+GICD_CTLR);
	mmio_write32((uint8_t*)context->dist+GICD_CTLR,control&~(GICD_CTLR_ENABLE_G1|GICD_CTLR_ENABLE_G1A));
	int error=wait32(context->dist,GICD_CTLR,GICD_CTLR_RWP,0);
	if(error)return error;
	clear_lines(context->dist,context->spis,IRQ_SPI_BASE,GICD_ICENABLER,GICD_ICPENDR,GICD_ICACTIVER);
	clear_lines(context->dist,context->espis,0,GICD_ICENABLERNE,GICD_ICPENDRNE,GICD_ICACTIVERNE);
	for(unsigned i=0;i<context->redistributor_count;i++){
		void*base=context->redistributors[i];
		void*sgi=(uint8_t*)base+GICR_SGI_BASE;
		clear_lines(sgi,IRQ_SPI_BASE,0,GICD_ICENABLER,GICD_ICPENDR,GICD_ICACTIVER);
		clear_lines(sgi,context->eppis,0,GICD_ICENABLERNE,GICD_ICPENDRNE,GICD_ICACTIVERNE);
		if((error=wait32(base,GICR_CTLR,GICR_CTLR_RWP,0)))return error;
	}
	mmio_write32((uint8_t*)context->dist+GICD_CTLR,0);
	if((error=wait32(context->dist,GICD_CTLR,GICD_CTLR_RWP,0)))return error;
	mem_barrier();
	return (mmio_read32((uint8_t*)context->dist+GICD_CTLR)&3)?EIO:0;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../drivers/soc/intc/gic-v3/gic-v3-internal.h"
#include<kernel/tests/selftest.h>

#if defined(__aarch64__)
static int gic_state_selftest(void){
	gic_v3 gic={.espis=64};
	irq_data data={.chip_data=&gic};
	bool state;
	unsigned passed=0,failed=0;
	#define check(test,message) do{ \
		if(test)passed++; \
		else{failed++;log_error("GIC state self test: %s",message);} \
	}while(0)
	if(!(gic.common.dist=zalloc(0x10000)))return ENOMEM;
	for(unsigned variant=0;variant<2;variant++){
		unsigned enable=variant?GICD_ISENABLERNE:GICD_ISENABLER;
		unsigned pending=variant?GICD_ISPENDRNE:GICD_ISPENDR;
		unsigned active=variant?GICD_ISACTIVERNE:GICD_ISACTIVER;
		unsigned index=variant?37:312;
		data.hwirq=variant?GIC_ESPI_BASE+index:index;
		unsigned offset=index/32U*4U,bit=BIT(index%32U);
		check(!gic_v3_get_state(&data,IRQCHIP_STATE_MASKED,&state)&&state,
			"an IRQ without its enable bit is masked");
		mmio_write32((uint8_t*)gic.common.dist+enable+offset,bit);
		mmio_write32((uint8_t*)gic.common.dist+active+offset,bit);
		check(!gic_v3_get_state(&data,IRQCHIP_STATE_MASKED,&state)&&!state,
			"read the standard or extended enable bank");
		check(!gic_v3_get_state(&data,IRQCHIP_STATE_ACTIVE,&state)&&state,
			"read an active IRQ independently of pending");
		check(!gic_v3_get_state(&data,IRQCHIP_STATE_PENDING,&state)&&!state,
			"an active IRQ need not be pending");
		mmio_write32((uint8_t*)gic.common.dist+pending+offset,bit);
		check(!gic_v3_get_state(&data,IRQCHIP_STATE_PENDING,&state)&&state,
			"read the standard or extended pending bank");
	}
	check(gic_v3_get_state(&data,IRQCHIP_STATE_LINE_LEVEL,&state)==ENOTSUP,
		"do not invent a line level from distributor state");
	state=true;
	data.hwirq=IRQ_LPI_BASE;
	check(gic_v3_get_state(&data,IRQCHIP_STATE_PENDING,&state)==ENOTSUP&&state,
		"LPI state needs ITS and pending-table support");
	for(unsigned id=1020;id<=GIC_INTID_SPURIOUS;id++){
		data.hwirq=id;
		check(gic_v3_get_state(&data,IRQCHIP_STATE_ACTIVE,&state)==EINVAL&&state,
			"special INTIDs have no distributor state");
	}
	data.hwirq=1;
	check(gic_v3_get_state(&data,IRQCHIP_STATE_PENDING,&state)==EINVAL&&state,
		"a private IRQ requires this CPU's redistributor");
	check(gic_v3_get_state(NULL,IRQCHIP_STATE_PENDING,&state)==EINVAL&&
		gic_v3_get_state(&data,IRQCHIP_STATE_PENDING,NULL)==EINVAL,
		"reject incomplete state queries");
	gic_v3 other={0};
	if(!(other.common.dist=zalloc(0x10000))){free(gic.common.dist);return ENOMEM;}
	data.hwirq=312;
	data.chip_data=&other;
	check(!gic_v3_get_state(&data,IRQCHIP_STATE_PENDING,&state)&&!state,
		"query the IRQ's controller rather than another distributor");
	data.chip_data=&gic;
	check(!gic_v3_get_state(&data,IRQCHIP_STATE_PENDING,&state)&&state,
		"another controller's query leaves shared state intact");
	free(other.common.dist);
	free(gic.common.dist);
	log_info("=== GIC state self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(gic_state,"gic-state","GIC state self test",gic_state_selftest,SELFTEST_DEFAULT);

static int gic_redist_selftest(void){
	gic_v3 gic={.eppis=64};
	uint8_t*rdist=zalloc(GICR_FRAME_SIZE);
	unsigned passed=0,failed=0;
	if(!rdist)return ENOMEM;
	#define check(test,message) do{if(test)passed++;else{failed++;log_error("FAIL: %s",message);}}while(0)
	mmio_write32(rdist+GICR_WAKER,GICR_WAKER_SLEEP|GICR_WAKER_ASLEEP);
	check(gic_v3_init_rdist(&gic,rdist)==ETIMEDOUT,"report a redistributor that keeps ChildrenAsleep set");
	check(!(mmio_read32(rdist+GICR_WAKER)&GICR_WAKER_SLEEP),"clear ProcessorSleep even when the wake indication is stuck");
	check(mmio_read32(rdist+GICR_SGI_BASE+GICD_IGROUPR)==UINT32_MAX,
		"configure private interrupt groups after the wake timeout");
	check(mmio_read8(rdist+GICR_SGI_BASE+GICD_IPRIORITYR+27U)==0xa0,
		"configure the virtual timer PPI priority after the wake timeout");
	check(mmio_read32(rdist+GICR_SGI_BASE+GICD_IGROUPRNE)==UINT32_MAX&&
		mmio_read8(rdist+GICR_SGI_BASE+GICD_IPRIORITYRNE+63U)==0xa0,
		"continue configuring extended private interrupts after timeout");
	mmio_write32(rdist+GICR_WAKER,GICR_WAKER_SLEEP);
	check(!gic_v3_init_rdist(&gic,rdist),"repeat initialization on a normally waking redistributor");
	check(!mmio_read32(rdist+GICR_WAKER),"leave the redistributor awake after reinitialization");
	free(rdist);
	log_info("GIC redistributor self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
	#undef check
}

REGISTER_DRIVER_SELFTEST(gic_redist,"gic-redist","GIC redistributor wake timeout",gic_redist_selftest,SELFTEST_DEFAULT);
#endif

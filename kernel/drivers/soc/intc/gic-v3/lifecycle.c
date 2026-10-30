/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "gic-v3"
#include"gic-v3-internal.h"

int gic_v3_probe(device*dev){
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
	if(!dev->acpi&&of_read_u64(&dev->of,"redistributor-stride",&stride)==0)
		gic->redist_stride=stride;
	gic->eppis=gic_v3_eppi_count(gic);
	if(!gic_v3_current_rdist(gic,NULL))return ENODEV;
	domain_max=gic->lpis?IRQ_COUNT:MAX(gic->common.lines,GIC_ESPI_BASE+gic->espis);
	gic->chip=(irq_chip){
		.name=pidr2==GICD_PIDR2_ARCH_V4?"gic-v4":"gic-v3",
		.data=gic,
		.ack=gic_v3_ack,
		.irq_to_hwirq=gic_v3_hwirq,
		.eoi=gic_v3_eoi,
		.enable=gic_v3_enable,
		.disable=gic_v3_disable,
		.get_state=gic_v3_get_state,
		.set_state=gic_v3_set_state,
		.set_type=gic_v3_set_type,
		.set_affinity=gic_v3_set_affinity,
		.send_ipi=gic_v3_send_ipi,
		.init_cpu=gic_v3_init_cpu,
	};
	gic->domain=irq_domain_create(
		gic->chip.name,dev->acpi?NULL:of_node_get_fdt(&dev->of),
		dev->acpi?-1:dev->of.node,
		domain_max,&gic->chip,&gic_v3_domain_ops,gic,NULL,
		IRQ_DOMAIN_IDENTITY|(dev->acpi?IRQ_DOMAIN_UNANCHORED:0)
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
		gicd_write64(&gic->common,GICD_IROUTER+i*8,boot->cpu_id&0xff00ffffffULL);
	gicd_write32(&gic->common,GICD_CTLR,GICD_CTLR_ARE_NS|GICD_CTLR_ENABLE_G1|GICD_CTLR_ENABLE_G1A);
	if((r=gic_wait_rwp(&gic->common,1000000))!=0)goto fail_domain;
	if((r=irq_domain_create_mappings(gic->domain,0,gic->common.lines))!=0)goto fail_domain;
	if(gic->espis&&(r=irq_domain_create_mappings(gic->domain,GIC_ESPI_BASE,gic->espis))!=0)goto fail_mappings;
	if(gic->eppis&&(r=irq_domain_create_mappings(gic->domain,GIC_EPPI_BASE,gic->eppis))!=0)goto fail_mappings;
	if((r=irq_set_primary_domain(gic->domain))!=0)goto fail_mappings;
	irq_init_cpu();
	if((typer&GICD_TYPER_MBIS)&&(r=gic_v3_mbi_init(dev,gic->domain))!=0)
		dev_warn(dev,"cannot initialize message based interrupts: %s",strerror(r));
	dev_info(
		dev,"%s with %u SPIs, %u EPPIs%s%s",gic->chip.name,
		gic->common.lines-IRQ_SPI_BASE,gic->eppis,
		gic->espis?" and extended SPIs":"",gic->lpis?", LPI capable":""
	);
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

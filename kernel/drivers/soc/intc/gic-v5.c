/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM Generic Interrupt Controller v5 CPU interface.  The v5 controller
 * moves interrupt acknowledge and state changes to the architected GCIE
 * system instructions; IRS and ITS are separate DT children.
 */

#define TAG "gic-v5"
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
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<kernel/core/irq.h>
#include<platform.h>
#include"gic-v5.h"

typedef struct gic_v5{
	irq_chip chip;
	irq_domain*domain;
}gic_v5;

#if defined(__aarch64__)
static bool gicv5_has_cpuif(void){
	uint64_t value;
	__asm__ volatile("mrs %0,S3_0_C0_C4_2":"=r"(value));
	return ((value>>12)&0xfU)!=0;
}

static bool gicv5_ppi_is_level(uint32_t id){
	uint64_t value=id<64?gicv5_read_s(GICV5_SYS_ICC_PPI_HMR0_EL1):
		gicv5_read_s(GICV5_SYS_ICC_PPI_HMR1_EL1);
	return (value&BIT(id%64))!=0;
}

static uint64_t gicv5_ack(irq_chip*chip){
	uint64_t value;
	(void)chip;
	value=gicv5_gicr_read(CDIA);
	if(value&BIT(32)){
		gicv5_gsb_ack();
		__asm__ volatile("isb":::"memory");
	}
	return (value&BIT(32))?value:UINT64_MAX;
}

static uint64_t gicv5_hwirq(irq_chip*chip,uint64_t token){
	(void)chip;
	return (token&BIT(32))?(token&UINT32_MAX):UINT64_MAX;
}

static void gicv5_eoi(irq_data*data,uint64_t token){
	uint32_t hwirq=(uint32_t)data->hwirq;
	(void)token;
	gicv5_gic_write(hwirq,CDDI);
	gicv5_gic_write(0,CDEOI);
}

static void gicv5_enable(irq_data*data){
	uint32_t h=(uint32_t)data->hwirq,id=h&GICV5_HWIRQ_ID_MASK;
	if((h&GICV5_HWIRQ_TYPE_MASK)==GICV5_HWIRQ_TYPE_PPI){
		uint64_t bit=1ULL<<(id%64);
		if(id<64)gicv5_write_s(
			gicv5_read_s(GICV5_SYS_ICC_PPI_ENABLER0_EL1)|bit,
			GICV5_SYS_ICC_PPI_ENABLER0_EL1
		);else gicv5_write_s(
			gicv5_read_s(GICV5_SYS_ICC_PPI_ENABLER1_EL1)|bit,
			GICV5_SYS_ICC_PPI_ENABLER1_EL1
		);
		__asm__ volatile("isb":::"memory");
		return;
	}
	gicv5_gic_write(h,CDEN);
}

static void gicv5_disable(irq_data*data){
	uint32_t h=(uint32_t)data->hwirq,id=h&GICV5_HWIRQ_ID_MASK;
	if((h&GICV5_HWIRQ_TYPE_MASK)==GICV5_HWIRQ_TYPE_PPI){
		uint64_t bit=1ULL<<(id%64);
		if(id<64)gicv5_write_s(
			gicv5_read_s(GICV5_SYS_ICC_PPI_ENABLER0_EL1)&~bit,
			GICV5_SYS_ICC_PPI_ENABLER0_EL1
		);else gicv5_write_s(
			gicv5_read_s(GICV5_SYS_ICC_PPI_ENABLER1_EL1)&~bit,
			GICV5_SYS_ICC_PPI_ENABLER1_EL1
		);
		__asm__ volatile("isb":::"memory");
		return;
	}
	gicv5_gic_write(h,CDDIS);
	gicv5_gsb_sys();
}

static int gicv5_set_type(irq_data*data,irq_type type){
	uint32_t h=(uint32_t)data->hwirq,id=h&GICV5_HWIRQ_ID_MASK;
	switch(h&GICV5_HWIRQ_TYPE_MASK){
		case GICV5_HWIRQ_TYPE_PPI:
			if(type==IRQ_TYPE_EDGE_RISING||type==IRQ_TYPE_EDGE_FALLING)
				return gicv5_ppi_is_level(id)?EINVAL:0;
			if(type==IRQ_TYPE_LEVEL_HIGH||type==IRQ_TYPE_LEVEL_LOW)
				return gicv5_ppi_is_level(id)?0:EINVAL;
			return EINVAL;
		case GICV5_HWIRQ_TYPE_SPI:
			return gic_v5_irs_set_spi_type(id,type);
		case GICV5_HWIRQ_TYPE_LPI:
			return type==IRQ_TYPE_EDGE_RISING?0:ENOTSUP;
		default:return EINVAL;
	}
}

static int gicv5_set_affinity(irq_data*data,uint64_t mask){
	uint32_t h=(uint32_t)data->hwirq;
	uint16_t iaffid;
	if((h&GICV5_HWIRQ_TYPE_MASK)==GICV5_HWIRQ_TYPE_PPI)return ENOTSUP;
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map)&&i<64;i++)
		if((mask&BIT(i))&&cpus_virt_map[i]){
			int r=gic_v5_irs_cpu_to_iaffid(i,&iaffid);
			if(r)return r;
			gicv5_gic_write(((uint64_t)iaffid<<32)|(h&GICV5_HWIRQ_TYPE_MASK)|
				(h&GICV5_HWIRQ_ID_MASK),CDAFF);
			return 0;
		}
	return ENODEV;
}

static void gicv5_init_cpu(irq_chip*chip){
	cpu*current=cpu_get_current();
	uint64_t priority=0x1f1f1f1f1f1f1f1fULL;
	(void)chip;
	gicv5_write_s(0,GICV5_SYS_ICC_PPI_ENABLER0_EL1);
	gicv5_write_s(0,GICV5_SYS_ICC_PPI_ENABLER1_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR0_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR1_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR2_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR3_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR4_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR5_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR6_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR7_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR8_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR9_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR10_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR11_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR12_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR13_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR14_EL1);
	gicv5_write_s(priority,GICV5_SYS_ICC_PPI_PRIORITYR15_EL1);
	gicv5_write_s(0x1f,GICV5_SYS_ICC_PCR_EL1);
	gicv5_write_s(GICV5_ICC_CR0_EN,GICV5_SYS_ICC_CR0_EL1);
	__asm__ volatile("isb":::"memory");
	if(current)(void)gic_v5_irs_register_cpu((unsigned)current->index);
}

static int gicv5_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type){
	uint32_t kind,id;
	(void)domain;
	if(spec->param_count<3)return EINVAL;
	kind=spec->param[0],id=spec->param[1];
	if(kind!=1&&kind!=3)return EINVAL;
	if(id>GICV5_HWIRQ_ID_MASK)return ERANGE;
	if(spec->param[2]&~0xfU)return EINVAL;
	*type=(irq_type)(spec->param[2]&0xfU);
	if(
		*type!=IRQ_TYPE_EDGE_RISING&&*type!=IRQ_TYPE_EDGE_FALLING&&*type!=IRQ_TYPE_EDGE_BOTH&&
		*type!=IRQ_TYPE_LEVEL_HIGH&&*type!=IRQ_TYPE_LEVEL_LOW
	)return EINVAL;
	if(kind==1){
		if(id>=128)return ERANGE;
		*type=gicv5_ppi_is_level(id)?IRQ_TYPE_LEVEL_LOW:IRQ_TYPE_EDGE_RISING;
	}
	*hwirq=GICV5_HWIRQ(kind==1?GICV5_HWIRQ_TYPE_PPI:GICV5_HWIRQ_TYPE_SPI,id);
	return 0;
}

static int gicv5_init_hwirq(uint32_t h){
	uint32_t type=h&GICV5_HWIRQ_TYPE_MASK,id=h&GICV5_HWIRQ_ID_MASK;
	cpu*current=cpu_get_current();
	uint16_t iaffid;
	uint64_t value;
	if(type==GICV5_HWIRQ_TYPE_PPI)return 0;
	value=((uint64_t)0x1f<<35)|type|id;
	gicv5_gic_write(value,CDPRI);
	if(!current)return ENODEV;
	if(gic_v5_irs_cpu_to_iaffid((unsigned)current->index,&iaffid)!=0)
		return EPROBE_DEFER;
	gicv5_gic_write(((uint64_t)iaffid<<32)|type|id,CDAFF);
	return 0;
}

static int gicv5_map(irq_domain*domain,irq_data*data){
	gic_v5*gic=domain->host_data;
	uint32_t h=(uint32_t)data->hwirq;
	unsigned id=h&GICV5_HWIRQ_ID_MASK,bits;
	int r;
	switch(h&GICV5_HWIRQ_TYPE_MASK){
		case GICV5_HWIRQ_TYPE_PPI:
			if(id>=128)return ERANGE;
			data->flags|=IRQ_DATA_PER_CPU;
			break;
		case GICV5_HWIRQ_TYPE_SPI:
			if((r=gic_v5_irs_spi_valid(id))!=0)return r;
			break;
		case GICV5_HWIRQ_TYPE_LPI:
			if(!(bits=gic_v5_irs_lpi_bits()))return EPROBE_DEFER;
			if(bits<32&&id>=BIT(bits))return ERANGE;
			data->flags|=IRQ_DATA_MSI;
			break;
		default:return EINVAL;
	}
	data->chip=&gic->chip,data->chip_data=gic;
	return gicv5_init_hwirq(h);
}

static const irq_domain_ops gicv5_domain_ops={
	.translate=gicv5_translate,
	.map=gicv5_map,
};
#endif

#if defined(__aarch64__)
static int gicv5_domain_rollback(gic_v5*gic,int error){
	int r;
	if(!gic->domain)return error;
	r=irq_domain_close(gic->domain);
	if(r)return r;
	r=irq_domain_dispose_mappings(gic->domain);
	if(r)return r;
	r=irq_domain_remove(gic->domain);
	if(r)return r;
	gic->domain=NULL;
	return error;
}
#endif

static int gicv5_probe(device*dev){
	gic_v5*gic;
	int r;
	if(unlikely(!dev||!(gic=dev->data)))return EINVAL;
#if defined(__aarch64__)
	if(!gicv5_has_cpuif())return ENOTSUP;
	if(gic->domain){
		if(gic->domain==irq_get_primary_domain())return 0;
		if((r=gicv5_domain_rollback(gic,0))!=0)return r;
	}
	gic->chip=(irq_chip){
		.name="gic-v5",
		.data=gic,
		.ack=gicv5_ack,
		.irq_to_hwirq=gicv5_hwirq,
		.eoi=gicv5_eoi,
		.enable=gicv5_enable,
		.disable=gicv5_disable,
		.set_type=gicv5_set_type,
		.set_affinity=gicv5_set_affinity,
		.init_cpu=gicv5_init_cpu,
	};
	gic->domain=irq_domain_create(
		"gic-v5",of_node_get_fdt(&dev->of),dev->of.node,
		1ULL<<32,&gic->chip,
		&gicv5_domain_ops,gic,NULL,IRQ_DOMAIN_IDENTITY
	);
	if(!gic->domain)return errno?:ENOMEM;
	if((r=irq_set_primary_domain(gic->domain))!=0){
		int cleanup=gicv5_domain_rollback(gic,r);
		if(gic->domain)dev->remove_pending=true;
		return cleanup;
	}
	irq_init_cpu();
	dev_info(dev,"ARM GICv5 CPU interface enabled");
	return 0;
#else
	(void)r;
	return ENOTSUP;
#endif
}

#if defined(__aarch64__)
static int gicv5_remove(device*dev){
	gic_v5*gic;
	if(unlikely(!dev||!(gic=dev->data)))return EINVAL;
	if(!gic->domain)return 0;
	if(gic->domain==irq_get_primary_domain())return EBUSY;
	return gicv5_domain_rollback(gic,0);
}
#endif

static const char gic_v5_name[]="ARM GICv5";
static const of_match gic_v5_of_match[]={
	{"arm,gic-v5",gic_v5_name},
	{NULL,NULL},
};

static driver gic_v5_driver={
	.id="arm-gic-v5",
	.name="ARM Generic Interrupt Controller v5",
	.type=DRIVER_INTC,
	.data_size=sizeof(gic_v5),
	.probe=gicv5_probe,
	#if defined(__aarch64__)
	.remove=gicv5_remove,
	#endif
	.of=(of_match*)gic_v5_of_match,
	.features={
		.early=true,
		.translatable=true,
	},
};

#ifdef CONFIG_FULL_SELFTEST
#if defined(__aarch64__)
extern int gicv5_test_rollback_domain(irq_domain*domain,bool*cleared);
int gicv5_test_rollback_domain(irq_domain*domain,bool*cleared){
	gic_v5 gic={.domain=domain};
	int r=gicv5_domain_rollback(&gic,EBUSY);
	if(cleared)*cleared=gic.domain==NULL;
	return r;
}
#else
extern int gicv5_test_rollback_domain(irq_domain*domain,bool*cleared);
int gicv5_test_rollback_domain(irq_domain*domain,bool*cleared){
	(void)domain;
	if(cleared)*cleared=false;
	return ENOTSUP;
}
#endif
#endif

REGISTER_DRIVER(gic_v5_driver);

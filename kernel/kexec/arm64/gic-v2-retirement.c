/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/irq-retirement.h>
#include<kernel/core/irq.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/mmio.h>
#include<platform.h>
#include"../../drivers/soc/intc/gic-common.h"
#include<errno.h>
#include<string.h>

#define GIC_RETIRE_GICC_CTLR 0x00U
#define GIC_RETIRE_GICC_PMR 0x04U

typedef enum gic_retirement_slot{
	GIC_RETIRE_DIST,
	GIC_RETIRE_CPUIF,
	GIC_RETIRE_LINES,
}gic_retirement_slot;

static int stop_gic_v2(const irq_retirement_state*state){
	void*dist=(void*)(uintn_t)state->data[GIC_RETIRE_DIST];
	void*cpuif=(void*)(uintn_t)state->data[GIC_RETIRE_CPUIF];
	unsigned lines=state->data[GIC_RETIRE_LINES];
	mmio_write32((uint8_t*)cpuif+GIC_RETIRE_GICC_CTLR,0);
	mmio_write32((uint8_t*)cpuif+GIC_RETIRE_GICC_PMR,0);
	mmio_write32((uint8_t*)dist+GICD_CTLR,0);
	mem_barrier();
	for(unsigned first=0;first<lines;first+=32){
		unsigned offset=first/32*4;
		mmio_write32((uint8_t*)dist+GICD_ICENABLER+offset,UINT32_MAX);
		mmio_write32((uint8_t*)dist+GICD_ICPENDR+offset,UINT32_MAX);
		mmio_write32((uint8_t*)dist+GICD_ICACTIVER+offset,UINT32_MAX);
	}
	mem_barrier();
	if((mmio_read32((uint8_t*)dist+GICD_CTLR)&3)||(mmio_read32((uint8_t*)cpuif+GIC_RETIRE_GICC_CTLR)&3))return EIO;
	return 0;
}

static int capture_gic_v2(irq_retirement_state*state){
	irq_domain*domain=irq_get_primary_domain();
	if(!domain||!domain->chip||strcmp(domain->chip->name,"gic-v2"))return ENOTSUP;
	device*dev=device_find_by_node(domain->fdt,domain->node);
	if(!dev)return ENODEV;
	spinlock_lock(&dev->lock);
	device_mem*dist=dev->res,*cpuif=dist?dist->next:NULL;
	int error=ENODEV;
	if(dev->status==DEVICE_STARTED&&dist&&cpuif&&dist->length>=0x1000&&cpuif->length>=0x100){
		state->primary=domain;
		state->stop=stop_gic_v2;
		state->data[GIC_RETIRE_DIST]=dist->base;
		state->data[GIC_RETIRE_CPUIF]=cpuif->base;
		unsigned lines=((mmio_read32((uint8_t*)(uintn_t)dist->base+GICD_TYPER)&31)+1)*32;
		state->data[GIC_RETIRE_LINES]=MIN(lines,GIC_INTID_SPURIOUS);
		error=0;
	}
	spinlock_unlock(&dev->lock);
	return error;
}

static irq_retirement_provider gic_provider={.name="gic-v2",.capture=capture_gic_v2};

static int register_gic_retirement(void){
	return irq_retirement_register(&gic_provider);
}

REGISTER_TASK_INIT(register_gic_retirement);

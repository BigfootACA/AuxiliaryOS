/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM Generic Interrupt Controller, version 2
 *
 * The distributor is global and is set up once; the cpu interface is banked
 * per cpu and has to be set up on every cpu that wants to take interrupts.
 * So does the enable state of the per cpu interrupt range (SGIs 0-15 and
 * PPIs 16-31), which is why irq_init_cpu() replays it.
 *
 */

#define TAG "gic"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/irq.h>
#include<platform.h>

// distributor
#define GICD_CTLR        0x000
#define GICD_TYPER       0x004
#define GICD_IGROUPR     0x080
#define GICD_ISENABLER   0x100
#define GICD_ICENABLER   0x180
#define GICD_ICPENDR     0x280
#define GICD_IPRIORITYR  0x400
#define GICD_ITARGETSR   0x800
#define GICD_ICFGR       0xC00

// cpu interface
#define GICC_CTLR        0x00
#define GICC_PMR         0x04
#define GICC_BPR         0x08
#define GICC_IAR         0x0C
#define GICC_EOIR        0x10

/*
 * Priorities are 8 bit but an implementation may ignore the low bits, so
 * only the top nibble is portable. Everything runs at one priority here:
 * this kernel has no use for interrupt nesting, and nesting is what a
 * priority scheme is for.
 */
#define GIC_PRIORITY     0xA0
#define GIC_PRIORITY_MASK 0xF0

// the id GICC_IAR returns when there was nothing to acknowledge
#define GIC_SPURIOUS     1023
#define GIC_ID_MASK      0x3FF

struct gic_state{
	void*dist;
	void*cpu;
	unsigned lines;
};

static struct gic_state gic;

static void gicd_write(unsigned off,uint32_t val){
	mmio_write32((uint8_t*)gic.dist+off,val);
}

static uint32_t gicd_read(unsigned off){
	return mmio_read32((uint8_t*)gic.dist+off);
}

static void gicc_write(unsigned off,uint32_t val){
	mmio_write32((uint8_t*)gic.cpu+off,val);
}

static uint32_t gicc_read(unsigned off){
	return mmio_read32((uint8_t*)gic.cpu+off);
}

// one byte per interrupt, four to a register
static void gic_write_byte(unsigned base,unsigned irq,uint8_t val){
	unsigned off=base+(irq&~3u);
	uint32_t reg=gicd_read(off);
	unsigned shift=(irq&3u)*8;
	reg&=~(0xFFu<<shift);
	reg|=(uint32_t)val<<shift;
	gicd_write(off,reg);
}

static unsigned gic_ack(void){
	uint32_t iar=gicc_read(GICC_IAR);
	unsigned id=iar&GIC_ID_MASK;
	if(unlikely(id>=GIC_SPURIOUS))return IRQ_SPURIOUS;
	/*
	 * The full IAR, not just the id, has to go back to EOIR for an SGI,
	 * because it carries the sending cpu. Nothing sends SGIs yet, so the
	 * id alone is enough and the caller does not have to carry the rest.
	 */
	return id;
}

static void gic_eoi(unsigned irq){
	if(unlikely(irq>=GIC_SPURIOUS))return;
	gicc_write(GICC_EOIR,irq);
}

static void gic_enable(unsigned irq){
	if(unlikely(!gic.dist||irq>=gic.lines))return;
	gicd_write(GICD_ISENABLER+(irq/32)*4,BIT(irq%32));
}

static void gic_disable(unsigned irq){
	if(unlikely(!gic.dist||irq>=gic.lines))return;
	gicd_write(GICD_ICENABLER+(irq/32)*4,BIT(irq%32));
}

static int gic_set_type(unsigned irq,irq_type type){
	uintn_t flags;
	uint32_t reg,mask;
	unsigned off,shift;
	if(unlikely(!gic.dist||irq>=gic.lines))RET(EINVAL);
	/*
	 * GICv2 exposes polarity as an implementation-specific signal property,
	 * not in ICFGR. The generic interface therefore accepts only the two modes
	 * every GICv2 can represent: rising edge and active-high level.
	 */
	if(unlikely(type!=IRQ_TYPE_EDGE_RISING&&type!=IRQ_TYPE_LEVEL_HIGH))
		RET(ENOTSUP);
	off=GICD_ICFGR+(irq/16)*4;
	shift=(irq%16)*2;
	mask=BIT(shift+1);
	/* Protect the distributor read-modify-write from an interrupt user. */
	flags=irq_save();
	reg=gicd_read(off);
	if(type==IRQ_TYPE_EDGE_RISING)reg|=mask;
	else reg&=~mask;
	gicd_write(off,reg);
	irq_restore(flags);
	RET(0);
}

static int gic_set_affinity(unsigned irq,uint64_t cpu_mask){
	uintn_t flags;
	if(unlikely(!gic.dist||irq<IRQ_SPI_BASE||irq>=gic.lines))RET(EINVAL);
	if(unlikely(!cpu_mask||(cpu_mask&~0xffULL)))RET(ERANGE);
	flags=irq_save();
	gic_write_byte(GICD_ITARGETSR,irq,(uint8_t)cpu_mask);
	irq_restore(flags);
	return 0;
}

/*
 * Per cpu state: the SGI and PPI range is banked, so every cpu has to
 * disable, deprioritise and re-enable its own copy, then open the priority
 * mask and switch its interface on.
 */
static void gic_init_cpu(void){
	unsigned i;
	if(unlikely(!gic.dist||!gic.cpu))return;
	// start from a known state, whatever firmware left behind
	gicd_write(GICD_ICENABLER,0xFFFFFFFF);
	gicd_write(GICD_ICPENDR,0xFFFFFFFF);
	for(i=0;i<IRQ_SPI_BASE;i++)
		gic_write_byte(GICD_IPRIORITYR,i,GIC_PRIORITY);
	// let everything through: there is only one priority in use
	gicc_write(GICC_PMR,GIC_PRIORITY_MASK);
	// no preemption groups
	gicc_write(GICC_BPR,0);
	gicc_write(GICC_CTLR,1);
}

static irq_chip gic_chip={
	.name     = "gic-v2",
	.ack      = gic_ack,
	.eoi      = gic_eoi,
	.enable   = gic_enable,
	.disable  = gic_disable,
	.set_type = gic_set_type,
	.set_affinity = gic_set_affinity,
	.init_cpu = gic_init_cpu,
};

static int gic_probe(device*dev){
	unsigned i;
	device_mem*dist,*cpuif;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	// reg[0] is the distributor and reg[1] the cpu interface, in that order
	if(unlikely(!(dist=dev->res)||!(cpuif=dist->next)))RET(ENODEV);
	if(unlikely(dist->length<0x1000||cpuif->length<0x100))RET(ERANGE);
	if(unlikely(gic.dist))RET(EBUSY);
	gic.dist=(void*)(uintn_t)dist->base;
	gic.cpu=(void*)(uintn_t)cpuif->base;
	/*
	 * TYPER.ITLinesNumber counts blocks of 32 lines minus one, so the
	 * highest id the distributor implements is 32*(N+1)-1. Anything above
	 * that reads as zero and writing to it does nothing.
	 */
	gic.lines=((gicd_read(GICD_TYPER)&0x1F)+1)*32;
	if(gic.lines>IRQ_COUNT)gic.lines=IRQ_COUNT;
	// distributor off while it is reconfigured
	gicd_write(GICD_CTLR,0);
	for(i=IRQ_SPI_BASE;i<gic.lines;i+=32){
		gicd_write(GICD_ICENABLER+(i/32)*4,0xFFFFFFFF);
		gicd_write(GICD_ICPENDR+(i/32)*4,0xFFFFFFFF);
	}
	for(i=IRQ_SPI_BASE;i<gic.lines;i++){
		gic_write_byte(GICD_IPRIORITYR,i,GIC_PRIORITY);
		// every shared interrupt goes to cpu 0 until something says otherwise
		gic_write_byte(GICD_ITARGETSR,i,1);
	}
	// shared interrupts default to level triggered
	for(i=IRQ_SPI_BASE;i<gic.lines;i+=16)
		gicd_write(GICD_ICFGR+(i/16)*4,0);
	gicd_write(GICD_CTLR,1);
	dev_info(
		dev,"gic-v2 with %u lines, dist 0x%"FMT_HN" cpu 0x%"FMT_HN,
		gic.lines,(uintn_t)dist->base,(uintn_t)cpuif->base
	);
	irq_set_chip(&gic_chip);
	// the cpu that probes the controller is the first that needs it
	irq_init_cpu();
	RET(0);
}

static const char*gic_v2="ARM GICv2";

static of_match gic_of_match[]={
	{"arm,cortex-a15-gic",&gic_v2},
	{"arm,cortex-a7-gic",&gic_v2},
	{"arm,cortex-a9-gic",&gic_v2},
	{"arm,gic-400",&gic_v2},
	{"arm,pl390",&gic_v2},
	{NULL,NULL},
};

static driver gic_driver={
	.id       = "arm-gic-v2",
	.name     = "ARM Generic Interrupt Controller v2",
	.type     = DRIVER_INTC,
	.probe    = gic_probe,
	.of       = gic_of_match,
	.features = {
		.mmio = true,
		.early = true,
		.translatable = true,
	},
};

REGISTER_DRIVER(gic_driver);

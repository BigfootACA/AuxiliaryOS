/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM architected memory-mapped timer, adapted from Linux
 * drivers/clocksource/arm_arch_timer_mmio.c.
 */

#define TAG "arch-timer-mmio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/core/irq.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/clockevent.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>

#define ARM_TIMER_MEM_MAX_FRAMES 8U

#define CNTTIDR                  0x08U
#define CNTTIDR_VIRT(_n)         (BIT(1)<<((_n)*4U))
#define CNTACR(_n)               (0x40U+(_n)*4U)
#define CNTACR_RPCT              BIT(0)
#define CNTACR_RVCT              BIT(1)
#define CNTACR_RFRQ              BIT(2)
#define CNTACR_RVOFF             BIT(3)
#define CNTACR_RWVT              BIT(4)
#define CNTACR_RWPT              BIT(5)
#define CNTACR_ALL               (CNTACR_RPCT|CNTACR_RVCT|CNTACR_RFRQ|\
	CNTACR_RVOFF|CNTACR_RWVT|CNTACR_RWPT)

#define CNTPCT_LO                0x00U
#define CNTVCT_LO                0x08U
#define CNTFRQ                   0x10U
#define CNTP_CVAL_LO             0x20U
#define CNTP_CTL                 0x2cU
#define CNTV_CVAL_LO             0x30U
#define CNTV_CTL                 0x3cU

#define ARCH_TIMER_CTRL_ENABLE   BIT(0)
#define ARCH_TIMER_CTRL_IT_MASK  BIT(1)

typedef enum arm_timer_access{
	ARM_TIMER_PHYS_ACCESS,
	ARM_TIMER_VIRT_ACCESS,
}arm_timer_access;

typedef struct arm_timer_frame{
	of_node node;
	uint64_t physical;
	uint64_t size;
	unsigned phys_irq;
	unsigned virt_irq;
	irq_type phys_type;
	irq_type virt_type;
	bool valid;
	bool has_phys_irq;
	bool has_virt_irq;
}arm_timer_frame;

typedef struct arm_mmio_timer{
	device*dev;
	uint8_t*control_base;
	uint8_t*frame_base;
	void*frame_mapping;
	size_t frame_mapping_size;
	arm_timer_frame frames[ARM_TIMER_MEM_MAX_FRAMES];
	arm_timer_access access;
	uint64_t frequency;
	unsigned irq;
	clocksource source;
	clockevent_device event;
}arm_mmio_timer;

static uint32_t arm_mmio_control(arm_mmio_timer*timer){
	return mmio_read32(timer->frame_base+(timer->access==ARM_TIMER_VIRT_ACCESS?CNTV_CTL:CNTP_CTL));
}

static void arm_mmio_write_control(arm_mmio_timer*timer,uint32_t value){
	mmio_write32(timer->frame_base+(timer->access==ARM_TIMER_VIRT_ACCESS?CNTV_CTL:CNTP_CTL),value);
}

static uint64_t arm_mmio_counter(arm_mmio_timer*timer){
	unsigned offset=timer->access==ARM_TIMER_VIRT_ACCESS?CNTVCT_LO:CNTPCT_LO;
	uint32_t high;
	uint32_t low;
	uint32_t check;
	do{
		high=mmio_read32(timer->frame_base+offset+4U);
		low=mmio_read32(timer->frame_base+offset);
		check=mmio_read32(timer->frame_base+offset+4U);
	}while(high!=check);
	return ((uint64_t)high<<32)|low;
}

static void arm_mmio_write_compare(arm_mmio_timer*timer,uint64_t value){
	unsigned offset=timer->access==ARM_TIMER_VIRT_ACCESS?CNTV_CVAL_LO:CNTP_CVAL_LO;
	mmio_write32(timer->frame_base+offset,(uint32_t)value);
	mmio_write32(timer->frame_base+offset+4U,(uint32_t)(value>>32));
}

static uint64_t arm_mmio_source_read(clocksource*source){
	arm_mmio_timer*timer=container_of(source,arm_mmio_timer,source);
	return arm_mmio_counter(timer);
}

static void arm_mmio_shutdown(clockevent_device*event){
	arm_mmio_timer*timer=container_of(event,arm_mmio_timer,event);
	uint32_t control=arm_mmio_control(timer);
	arm_mmio_write_control(timer,(control&~ARCH_TIMER_CTRL_ENABLE)|ARCH_TIMER_CTRL_IT_MASK);
}

static int arm_mmio_next_event(uint64_t cycles,clockevent_device*event){
	arm_mmio_timer*timer=container_of(event,arm_mmio_timer,event);
	uint64_t count;
	uint32_t control=arm_mmio_control(timer);
	if(!cycles)cycles=1;
	arm_mmio_write_control(timer,(control&~ARCH_TIMER_CTRL_ENABLE)|ARCH_TIMER_CTRL_IT_MASK);
	count=arm_mmio_counter(timer);
	if(UINT64_MAX-count<cycles)cycles=UINT64_MAX-count;
	arm_mmio_write_compare(timer,count+cycles);
	arm_mmio_write_control(timer,(control|ARCH_TIMER_CTRL_ENABLE)&~ARCH_TIMER_CTRL_IT_MASK);
	return 0;
}

static int arm_mmio_parse_frames(arm_mmio_timer*timer){
	fdt tree=of_node_get_fdt(&timer->dev->of);
	int child;
	int r;
	if(unlikely(!tree))return ENODEV;
	fdt_for_each_subnode(child,tree,timer->dev->of.node){
		arm_timer_frame*frame;
		of_node node={.fdt=timer->dev->of.fdt,.node=child};
		uint32_t number;
		if(!of_is_enabled(&node))continue;
		if(of_read_u32(&node,"frame-number",&number)!=0||number>=ARM_TIMER_MEM_MAX_FRAMES)return EINVAL;
		frame=&timer->frames[number];
		if(frame->valid)return EEXIST;
		if((r=of_address_to_resource(&node,0,&frame->physical,&frame->size))!=0)return r;
		if(frame->size<CNTV_CTL+sizeof(uint32_t)||frame->size>SIZE_MAX||frame->physical>UINTN_MAX)return ERANGE;
		frame->node=node;
		r=of_irq_get(&node,0,&frame->phys_irq,&frame->phys_type);
		if(!r)frame->has_phys_irq=true;
		else if(r!=ENOENT)return r;
		r=of_irq_get(&node,1,&frame->virt_irq,&frame->virt_type);
		if(!r)frame->has_virt_irq=true;
		else if(r!=ENOENT)return r;
		frame->valid=true;
	}
	return 0;
}

static arm_timer_frame*arm_mmio_select_frame(arm_mmio_timer*timer){
	arm_timer_frame*best=NULL;
	uint32_t identifier=mmio_read32(timer->control_base+CNTTIDR);
	for(unsigned id=0;id<ARM_TIMER_MEM_MAX_FRAMES;id++){
		arm_timer_frame*frame=&timer->frames[id];
		uint32_t access;
		if(!frame->valid)continue;
		mmio_write32(timer->control_base+CNTACR(id),CNTACR_ALL);
		access=mmio_read32(timer->control_base+CNTACR(id));
		if(
			(identifier&CNTTIDR_VIRT(id))&&
			(access&(CNTACR_RWVT|CNTACR_RVCT))==(CNTACR_RWVT|CNTACR_RVCT)&&frame->has_virt_irq
		){
			timer->access=ARM_TIMER_VIRT_ACCESS;
			return frame;
		}
		if((access&(CNTACR_RWPT|CNTACR_RPCT))==(CNTACR_RWPT|CNTACR_RPCT)&&frame->has_phys_irq){
			timer->access=ARM_TIMER_PHYS_ACCESS;
			best=frame;
		}
	}
	return best;
}

static int arm_mmio_map_frame(arm_mmio_timer*timer,const arm_timer_frame*frame){
	memory_map_flags flags={.num=MEM_FLAG_RW};
	uint64_t aligned;
	size_t offset;
	size_t span;
	if(unlikely(!frame||frame->size>SIZE_MAX))return EINVAL;
	offset=(size_t)(frame->physical&(PAGE_SIZE-1U));
	aligned=frame->physical-offset;
	if((size_t)frame->size>SIZE_MAX-offset||(size_t)frame->size+offset>SIZE_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	span=round_up((size_t)frame->size+offset,PAGE_SIZE);
	timer->frame_mapping=vmap_phys((uintn_t)aligned,span,MEM_MMIO,flags);
	if(unlikely(!timer->frame_mapping))return errno?:ENOMEM;
	timer->frame_mapping_size=span;
	timer->frame_base=(uint8_t*)timer->frame_mapping+offset;
	return 0;
}

static void arm_mmio_unmap(arm_mmio_timer*timer){
	if(timer->frame_mapping)vfree(timer->frame_mapping);
	timer->frame_mapping=NULL;
	timer->frame_base=NULL;
	timer->frame_mapping_size=0;
}

static int arm_mmio_timer_probe(device*dev){
	arm_mmio_timer*timer;
	arm_timer_frame*frame;
	irq_type type;
	uint32_t frequency=0;
	int event_result;
	int source_result;
	int r;
	if(unlikely(!dev||!(timer=dev->data)||!dev->res||dev->res->next||dev->res->length<CNTACR(ARM_TIMER_MEM_MAX_FRAMES)))return ENODEV;
	memzero(timer,sizeof(*timer));
	timer->dev=dev;
	timer->control_base=(uint8_t*)(uintptr_t)dev->res->base;
	if((r=arm_mmio_parse_frames(timer))!=0)return r;
	if(!(frame=arm_mmio_select_frame(timer)))return ENODEV;
	if((r=arm_mmio_map_frame(timer,frame))!=0)return r;
	if(of_read_u32(&dev->of,"clock-frequency",&frequency)!=0||!frequency)
		frequency=mmio_read32(timer->frame_base+CNTFRQ);
	timer->frequency=frequency?:clocksource_frequency();
	if(!timer->frequency){
		r=ENODEV;
		goto fail;
	}
	if(timer->access==ARM_TIMER_VIRT_ACCESS){
		timer->irq=frame->virt_irq;
		type=frame->virt_type;
	}else{
		timer->irq=frame->phys_irq;
		type=frame->phys_type;
	}
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(timer->irq,type))!=0&&r!=ENOTSUP)
		goto fail;
	timer->event=(clockevent_device){
		.name="arch_mem_timer",
		.irq=timer->irq,
		.rating=400,
		.frequency=timer->frequency,
		.tick_cycles=MAX(timer->frequency/100U,1U),
		.min_delta=15,
		.max_delta=BITMASK(56),
		.set_next_event=arm_mmio_next_event,
		.shutdown=arm_mmio_shutdown,
	};
	timer->source=(clocksource){
		.name="arch_mmio_counter",
		.read=arm_mmio_source_read,
		.frequency=timer->frequency,
		.rating=300,
		.mask_bits=56,
	};
	arm_mmio_shutdown(&timer->event);
	event_result=clockevent_register(&timer->event);
	source_result=clocksource_register(&timer->source);
	if(event_result&&event_result!=EBUSY&&!timer->source.registered){
		r=event_result;
		goto fail;
	}
	if(source_result&&source_result!=EBUSY&&!timer->event.registered){
		r=source_result;
		goto fail;
	}
	if(!timer->event.registered&&!timer->source.registered){
		arm_mmio_unmap(timer);
		dev_info(dev,"architected MMIO timer superseded by higher-rated timers");
		return 0;
	}
	dev_info(
		dev,
		"architected MMIO timer frame %u at 0x%"FMT_H64" (%"FMT_U64" Hz, %s)",
		(unsigned)(frame-timer->frames),frame->physical,timer->frequency,timer->access==ARM_TIMER_VIRT_ACCESS?"virtual":"physical"
	);
	return 0;
fail:
	arm_mmio_unmap(timer);
	return r;
}

static int arm_mmio_timer_remove(device*dev){
	arm_mmio_timer*timer=dev?dev->data:NULL;
	if(unlikely(!timer))return EINVAL;
	if(timer->event.registered||timer->source.registered)return EBUSY;
	arm_mmio_unmap(timer);
	memzero(timer,sizeof(*timer));
	return 0;
}

static of_match arm_mmio_timer_matches[]={
	{"arm,armv7-timer-mem",NULL},
	{NULL,NULL},
};

static driver arm_mmio_timer_driver={
	.id="arm-arch-timer-mmio",
	.name="ARM Architected MMIO Timer",
	.type=DRIVER_TIMER,
	.data_size=sizeof(arm_mmio_timer),
	.probe=arm_mmio_timer_probe,
	.remove=arm_mmio_timer_remove,
	.of=arm_mmio_timer_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(arm_mmio_timer_driver);

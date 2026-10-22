/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"gic-v3-retirement-private.h"

static int redist_frames(gic_v3_retirement*context,gic_v3*gic){
	uint32_t region_count=1;
	if(of_read_u32(&gic->dev->of,"#redistributor-regions",&region_count))region_count=1;
	if(!region_count)return EINVAL;
	device_mem*region=gic->redists;
	for(unsigned index=0;index<region_count;index++,region=region->next){
		if(!region)return ENODEV;
		uint64_t offset=0;
		while(offset+GICR_FRAME_SIZE<=region->length){
			void*base=(void*)(uintn_t)(region->base+offset);
			uint64_t typer=mmio_read64((uint8_t*)base+GICR_TYPER);
			if(context->redistributor_count==GIC_RETIRE_REDIST_LIMIT)return E2BIG;
			/* GICv4 frames are retired with any resident vPE; see stop_memory. */
			if((typer&GICR_TYPER_VLPIS)&&region->length-offset<GICR_VLPI_FRAME_SIZE)return ERANGE;
			context->virtual_lpis[context->redistributor_count]=!!(typer&GICR_TYPER_VLPIS);
			context->redistributors[context->redistributor_count++]=base;
			if(typer&GICR_TYPER_LAST)break;
			uint64_t stride=gic->redist_stride?:GICR_FRAME_SIZE;
			if(stride<GICR_FRAME_SIZE||offset>UINT64_MAX-stride)return EINVAL;
			offset+=stride;
		}
	}
	return context->redistributor_count?0:ENODEV;
}

int gic_v3_retirement_collect(gic_v3_retirement*context){
	if(!context)return EINVAL;
	irq_domain*primary=irq_get_primary_domain();
	if(!primary||!primary->chip||strcmp(primary->chip->name,"gic-v3"))return ENOTSUP;
	gic_v3*gic=primary->host_data;
	if(!gic||!gic->dev||gic->dev->status!=DEVICE_STARTED)return ENODEV;
	context->primary=primary;
	context->controller=gic->dev;
	context->dist=gic->common.dist;
	context->spis=gic->common.lines;
	context->espis=gic->espis;
	context->eppis=gic->eppis;
	int error=redist_frames(context,gic);
	if(error)return error;
	/* Device handoff already reserved lifecycle mutations before this capture. */
	for(list_ext*entry=list_first_ext(drv_devices);entry;entry=list_next_ext(entry)){
		device*dev=entry->data;
		if(!dev||!dev->driver||dev->status!=DEVICE_STARTED||strcmp(dev->driver->id,"gic-v3-its"))continue;
		irq_domain*domain=irq_domain_find(of_node_get_fdt(&dev->of),dev->of.node);
		if(!domain||domain->parent!=primary)continue;
		if(!dev->res||dev->res->length<=GITS_TRANSLATER)return ENODEV;
		if(context->its_count==GIC_RETIRE_ITS_LIMIT)return E2BIG;
		unsigned slot=context->its_count++;
		context->its_devices[slot]=dev;
		context->its_bases[slot]=(void*)(uintn_t)dev->res->base;
	}
	return 0;
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/firmware/acpi-dt.h>

static void timer_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	acpi_dt_timer*timer=&context->timer;
	if(timer->found)return;
	for(size_t which=0;which<ARRAY_SIZE(timer->gsi);which++)if(acpi_dt_get_interrupt(context->fdt,node,which,timer->gsi+which,timer->flags+which)){
		acpi_dt_error("the timer declares fewer than %zu interrupts",ARRAY_SIZE(timer->gsi));
		return;
	}
	timer->found=true;
}


#ifndef ACPI_DT_HOST
static uint32_t timer_flags(uint32_t flags){
	uint32_t out=0;
	if(flags&(ACPI_DT_IRQ_EDGE_RISING|ACPI_DT_IRQ_EDGE_FALLING))out|=ACPI_TIMER_INTERRUPT_EDGE;
	if(flags&(ACPI_DT_IRQ_LEVEL_LOW|ACPI_DT_IRQ_EDGE_FALLING))out|=ACPI_TIMER_INTERRUPT_LOW;
	return out;
}

static int describe_timer_blocks(const void*fdt,acpi_description_builder*builder){
	uint32_t index=0;
	for(int node=acpi_dt_find_compatible(fdt,"arm,armv7-timer-mem");node>=0;node=acpi_dt_next_compatible(fdt,node,"arm,armv7-timer-mem")){
		acpi_object_description object={.kind=ACPI_OBJECT_TIMER_BLOCK,.uid=index};
		int frame;
		if(!acpi_dt_is_enabled(fdt,node)||acpi_dt_get_reg(fdt,node,0,&object.timer_block.control,NULL))continue;
		fdt_for_each_subnode(frame,fdt,node){
			acpi_timer_frame*out=object.timer_block.frames+object.timer_block.count;
			uint64_t number;
			uint32_t flags;
			if(object.timer_block.count==ACPI_TIMER_BLOCK_FRAMES)break;
			if(!acpi_dt_is_enabled(fdt,frame)||acpi_dt_get_integer(fdt,frame,"frame-number",&number))continue;
			if(acpi_dt_get_reg(fdt,frame,0,&out->base,NULL)||acpi_dt_get_interrupt(fdt,frame,0,&out->gsi,&flags))continue;
			out->number=(uint8_t)number;
			out->flags=timer_flags(flags);
			if(acpi_dt_get_reg(fdt,frame,1,&out->el0_base,NULL))out->el0_base=UINT64_MAX;
			if(!acpi_dt_get_interrupt(fdt,frame,1,&out->virtual_gsi,&flags))out->virtual_flags=timer_flags(flags);
			out->always_on=true;
			object.timer_block.count++;
		}
		if(!object.timer_block.count)continue;
		acpi_object_token token;
		int error=acpi_description_add(builder,&object,&token);
		if(error)return error;
		index++;
	}
	return 0;
}

/* The PEP owns deep idle on Qualcomm systems; no GT Block is published. */
static int qualcomm_timer(acpi_description_builder*builder){
	acpi_object_description object;
	acpi_object_token token;
	int error=acpi_description_find(builder,ACPI_OBJECT_TIMER,0,&token);
	if(error)return error==ENOENT?0:error;
	if((error=acpi_description_get(builder,token,&object)))return error;
	for(unsigned i=0;i<ACPI_TIMER_INDEX_COUNT;i++)if(object.timer.gsi[i])object.timer.flags[i]|=ACPI_TIMER_ALWAYS_ON;
	return acpi_description_put(builder,token,&object);
}

static int timer_objects(acpi_dt_context*context,acpi_description_builder*builder,acpi_object_kind kind){
	if(kind!=ACPI_OBJECT_TIMER_BLOCK)return 0;
	if(acpi_dt_compatible_contains(context->fdt,0,"qcom,"))return qualcomm_timer(builder);
	return describe_timer_blocks(context->fdt,builder);
}
#endif

const driver_acpi_ops arm_timer_acpi={
	.dt_order=ACPI_DT_TIMER,
	#ifndef ACPI_DT_HOST
	.dt_objects=timer_objects,
	#endif
	.dt_describe=timer_add,
};

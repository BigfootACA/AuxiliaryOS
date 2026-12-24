/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Ungate the clock branches published devices name, from \_SB._INI. */

#include<kernel/firmware/acpi-dt.h>
#include"acpi.h"
#include<stdlib.h>

#define CLOCK_MAX_BRANCHES 128
#define CLOCK_MAX_CONTROLLERS 8
#define CLOCK_NAME_LENGTH 5

typedef struct clock_controller{
	int node;
	uint64_t base;
	uint64_t size;
	const acpi_clock_controller*table;
	char region[CLOCK_NAME_LENGTH];
}clock_controller;

typedef struct clock_enable{
	size_t controller;
	uint32_t offset;
	uint32_t mask;
	char field[CLOCK_NAME_LENGTH];
}clock_enable;

typedef struct clock_state{
	clock_controller controllers[CLOCK_MAX_CONTROLLERS];
	size_t controller_count;
	clock_enable enables[CLOCK_MAX_BRANCHES];
	size_t enable_count;
	aml_field_entry fields[CLOCK_MAX_BRANCHES];
}clock_state;

static void clock_name(char*name,const char*prefix,size_t index){
	static const char hex[]="0123456789ABCDEF";
	name[0]=prefix[0];
	name[1]=hex[(index>>8)&0xf];
	name[2]=hex[(index>>4)&0xf];
	name[3]=hex[index&0xf];
	name[4]=0;
}

/* Controllers whose register map is known; any other is left alone. */
static const acpi_clock_soc*const clock_socs[]={&acpi_clock_sm8750,&acpi_clock_eliza};

static const acpi_clock_controller*clock_table_for(const void*fdt,int node){
	for(size_t soc=0;soc<ARRAY_SIZE(clock_socs);soc++)
		for(size_t i=0;i<clock_socs[soc]->count;i++){
			const acpi_clock_controller*controller=clock_socs[soc]->controllers+i;
			if(acpi_dt_is_compatible(fdt,node,controller->compatible))return controller;
		}
	return NULL;
}

/* Remembered so every branch on the same part shares one operation region. */
static int clock_controller_for(clock_state*state,acpi_dt_context*context,int node){
	const acpi_clock_controller*table;
	uint64_t base,size;
	for(size_t i=0;i<state->controller_count;i++)if(state->controllers[i].node==node)return (int)i;
	if(state->controller_count>=CLOCK_MAX_CONTROLLERS)return -1;
	if(!(table=clock_table_for(context->fdt,node)))return -1;
	if(acpi_dt_get_reg(context->fdt,node,0,&base,&size))return -1;
	clock_controller*controller=state->controllers+state->controller_count;
	controller->node=node;
	controller->base=base;
	controller->size=size;
	controller->table=table;
	clock_name(controller->region,"CLK",state->controller_count);
	return (int)state->controller_count++;
}

static const acpi_clock_branch*clock_branch_for(const acpi_clock_controller*table,uint32_t index){
	for(size_t i=0;i<table->count;i++)if(table->branches[i].index==index)return &table->branches[i];
	return NULL;
}

static void clock_record(clock_state*state,acpi_dt_context*context,int device,int controller_node,uint32_t index){
	const acpi_clock_branch*branch;
	int controller=clock_controller_for(state,context,controller_node);
	if(controller<0){
		if(!acpi_dt_is_mmio(context->fdt,controller_node))return;
		acpi_dt_warn(
			"%s wants a clock from %s, whose register map this build has not got",
			fdt_get_name(context->fdt,device,NULL),fdt_get_name(context->fdt,controller_node,NULL)
		);
		return;
	}
	if(!(branch=clock_branch_for(state->controllers[controller].table,index))){
		acpi_dt_warn(
			"%s wants %s clock %u, which this table does not map",
			fdt_get_name(context->fdt,device,NULL),state->controllers[controller].table->compatible,index
		);
		return;
	}
	for(size_t i=0;i<state->enable_count;i++)
		if(state->enables[i].controller==(size_t)controller&&state->enables[i].offset==branch->enable_offset){
			state->enables[i].mask|=branch->enable_mask;
			return;
		}
	if(state->enable_count>=CLOCK_MAX_BRANCHES){
		acpi_dt_warn(
			"%s's %s clock %u is one more register than fits; it stays gated",
			fdt_get_name(context->fdt,device,NULL),state->controllers[controller].table->compatible,index
		);
		return;
	}
	clock_enable*enable=state->enables+state->enable_count;
	enable->controller=(size_t)controller;
	enable->offset=branch->enable_offset;
	enable->mask=branch->enable_mask;
	clock_name(enable->field,"B",state->enable_count);
	state->enable_count++;
}

/* How wide an entry is belongs to the controller (#clock-cells), so each is read before the next is found. */
static void clock_read_device(clock_state*state,acpi_dt_context*context,int node){
	const uint32_t*clocks;
	int length,cursor,controller;
	uint64_t cells;
	/* The GPU's clocks belong to its GMU, where the upstream tree lists them; GPU0 leaves them to the graphics driver. */
	if(acpi_dt_is_compatible(context->fdt,node,"qcom,adreno"))return;
	clocks=fdt_getprop(context->fdt,node,"clocks",&length);
	if(!clocks||length<=0)return;
	if(length%(int)sizeof(uint32_t)){
		acpi_dt_warn("%s's clocks are not whole cells",fdt_get_name(context->fdt,node,NULL));
		return;
	}
	length/=(int)sizeof(uint32_t);
	for(cursor=0;cursor<length;){
		controller=acpi_dt_node_by_phandle(context->fdt,fdt32_to_cpu(clocks[cursor]));
		cursor++;
		if(controller<0)break;
		if(acpi_dt_get_integer(context->fdt,controller,"#clock-cells",&cells))break;
		if(cells>(uint64_t)(length-cursor)){
			acpi_dt_warn(
				"%s's clocks end inside the entry for %s",
				fdt_get_name(context->fdt,node,NULL),fdt_get_name(context->fdt,controller,NULL)
			);
			break;
		}
		if(cells>=1)clock_record(state,context,node,controller,fdt32_to_cpu(clocks[cursor]));
		cursor+=(int)cells;
	}
}

static void clock_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_field_entry entry;
	aml_bytes field,mask,expression;
	size_t above,field_count;
	clock_state*state=calloc(1,sizeof(*state));
	if(!state){
		scope->error=ENOMEM;
		return;
	}
	for(size_t i=0;i<context->namespace.count;i++)clock_read_device(state,context,context->namespace.entries[i].node);
	if(!state->enable_count){
		free(state);
		return;
	}
	for(size_t index=0;index<state->controller_count;index++){
		const clock_controller*controller=state->controllers+index;
		aml_gen_operation_region(scope,controller->region,0,controller->base,(uint32_t)controller->size);
		field_count=0;
		for(size_t i=0;i<state->enable_count;i++){
			if(state->enables[i].controller!=index)continue;
			state->fields[field_count].name=state->enables[i].field;
			state->fields[field_count].byte_offset=state->enables[i].offset;
			field_count++;
		}
		/* A field list is written as a run of gaps, so it has to climb. */
		for(size_t i=1;i<field_count;i++){
			entry=state->fields[i];
			for(above=i;above>0&&state->fields[above-1].byte_offset>entry.byte_offset;above--)
				state->fields[above]=state->fields[above-1];
			state->fields[above]=entry;
		}
		if(field_count)aml_gen_field(scope,controller->region,state->fields,field_count);
	}
	for(size_t i=0;i<state->enable_count;i++){
		aml_bytes_init(&field);
		aml_bytes_init(&mask);
		aml_bytes_init(&expression);
		aml_gen_name_ref(&field,state->enables[i].field);
		aml_gen_integer(&mask,state->enables[i].mask);
		aml_gen_or(&expression,&field,&mask,&field);
		aml_bytes_append_bytes(&context->system_init,&expression);
		aml_bytes_free(&expression);
		aml_bytes_free(&mask);
		aml_bytes_free(&field);
	}
	acpi_dt_info(
		"%u branches ungated across %u controllers in \\_SB._INI",(unsigned)state->enable_count,(unsigned)state->controller_count
	);
	free(state);
}

const driver_acpi_ops qcom_gcc_acpi={
	.dt_order=ACPI_DT_CLOCK,
	.dt_end=clock_end,
};
ACPI_DRIVER_HOST(qcom_gcc_acpi,NULL,false);

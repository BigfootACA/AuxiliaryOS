/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Independent description provider for what only the device tree knows:
 * SoC devices in \_SB, IORT, PPTT, DBG2 and CSRT, the GENI console and the
 * memory-mapped timer. It reads the boot tree, never probes hardware, and
 * describes devices whether or not a driver bound them.
 */

#define TAG "acpi-dt"
#include"acpi-dt.h"
#include"../description-private.h"
#include<kernel/core/kexec.h>
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/soc/qcom/smem.h>
#include<kernel/soc/qcom/spmi-pmic-arb.h>
#include<kernel/task/sync.h>
#include<stdlib.h>

#define SMEM_HOST_ANY UINT32_MAX
#define SMEM_HW_SW_BUILD_ID 137
#define SOCINFO_VERSION_OFFSET 8

static mutex provider_lock;
static void*shared_page;
static uint64_t shared_physical;

static int socinfo_address(void*context,uint64_t*address){
	(void)context;
	size_t size=0;
	void*socinfo=qcom_smem_is_available()?qcom_smem_get(SMEM_HOST_ANY,SMEM_HW_SW_BUILD_ID,&size):NULL;
	if(!socinfo)return ENOENT;
	*address=qcom_smem_virt_to_phys(socinfo);
	return *address?0:ENOENT;
}

static int chip_version(void*context,uint32_t*version){
	(void)context;
	size_t size=0;
	const uint8_t*socinfo=qcom_smem_is_available()?qcom_smem_get(SMEM_HOST_ANY,SMEM_HW_SW_BUILD_ID,&size):NULL;
	if(!socinfo||size<SOCINFO_VERSION_OFFSET+sizeof(*version))return ENOENT;
	memcpy(version,socinfo+SOCINFO_VERSION_OFFSET,sizeof(*version));
	return 0;
}

static int spmi_arbiter(void*context,uint64_t core,uint32_t*version,uint32_t*features){
	(void)context;
	return qcom_spmi_pmic_arb_identity(core,version,features);
}

/* One zeroed page below 4 GiB kept from the next OS, reused across builds. */
static int reserve_page(void*context,uint64_t*address){
	(void)context;
	if(!shared_page){
		void*page=mm_mem_alloc_align_below(PAGE_SIZE,PAGE_SIZE,UINT32_MAX);
		if(!page)return ENOMEM;
		uintn_t physical=mm_virt_to_phys((uintn_t)page);
		int error=physical==UINTN_MAX?EFAULT:kexec_reserve_physical(physical,PAGE_SIZE);
		if(error){
			mm_mem_free(page);
			return error;
		}
		memset(page,0,PAGE_SIZE);
		shared_page=page;
		shared_physical=physical;
	}
	*address=shared_physical;
	return 0;
}

static uint32_t timer_flags(uint32_t flags){
	uint32_t out=0;
	if(flags&(ACPI_DT_IRQ_EDGE_RISING|ACPI_DT_IRQ_EDGE_FALLING))out|=ACPI_TIMER_INTERRUPT_EDGE;
	if(flags&(ACPI_DT_IRQ_LEVEL_LOW|ACPI_DT_IRQ_EDGE_FALLING))out|=ACPI_TIMER_INTERRUPT_LOW;
	return out;
}

/* A wake-up timer for CPUs whose own timer stops in deep idle. */
static int describe_timer_blocks(const void*fdt,acpi_description_builder*builder){
	uint32_t index=0;
	for(int node=acpi_dt_find_compatible(fdt,"arm,armv7-timer-mem");node>=0;node=fdt_node_offset_by_compatible(fdt,node,"arm,armv7-timer-mem")){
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

static int describe_console(acpi_dt_context*context,acpi_description_builder*builder){
	acpi_dt_line line;
	if(!context->has_console||!context->console.has_interrupt)return 0;
	acpi_object_description object={.kind=ACPI_OBJECT_UART,.uid=0,.name="UARD"};
	object.uart.type=ACPI_SERIAL_GENI;
	object.uart.width=ACPI_SERIAL_32BIT;
	object.uart.base=context->console.base;
	object.uart.size=context->console.size;
	object.uart.gsi=context->console.gsi;
	object.uart.console=true;
	if(acpi_dt_parse_line(context->console.options,&line))object.uart.baud=line.baud;
	acpi_object_token token;
	return acpi_description_add(builder,&object,&token);
}

static int add_table(acpi_description_builder*builder,acpi_dt_context*context,int(*build)(acpi_dt_context*,acpi_dt_table*)){
	acpi_dt_table table={0};
	int error=build(context,&table);
	if(error)return error==ENODEV?0:error;
	acpi_object_description object={.kind=ACPI_OBJECT_TABLE};
	memcpy(object.table.signature,table.signature,4);
	object.table.revision=table.revision;
	object.table.data=table.data;
	object.table.size=table.size;
	acpi_object_token token;
	error=acpi_description_add(builder,&object,&token);
	free(table.data);
	return error;
}

static int collect(const acpi_description_context*description,acpi_description_builder*builder){
	static const acpi_dt_services services={
		.socinfo=socinfo_address,
		.chip_version=chip_version,
		.spmi_arbiter=spmi_arbiter,
		.reserve_page=reserve_page,
	};
	acpi_dt_context context;
	if(description->view!=ACPI_RESOURCE_VIEW_PHYSICAL||!fdt_virt_address)return 0;
	mutex_lock_uninterruptible(&provider_lock);
	int error=acpi_dt_context_create(&context,fdt_virt_address,&services);
	if(error){
		mutex_unlock(&provider_lock);
		return error==ENOENT?0:error;
	}
	acpi_dt_run_drivers(&context);
	error=context.devices.error;
	if(!error&&context.devices.size){
		acpi_object_description object={.kind=ACPI_OBJECT_AML};
		object.aml.data=context.devices.data;
		object.aml.size=context.devices.size;
		object.aml.processors=context.topology.core_count!=0;
		acpi_object_token token;
		error=acpi_description_add(builder,&object,&token);
	}
	if(!error)error=add_table(builder,&context,acpi_dt_build_iort);
	if(!error)error=add_table(builder,&context,acpi_dt_build_pptt);
	if(!error)error=add_table(builder,&context,acpi_dt_build_dbg2);
	if(!error)error=add_table(builder,&context,acpi_dt_build_csrt);
	if(!error)error=describe_console(&context,builder);
	if(!error)error=describe_timer_blocks(fdt_virt_address,builder);
	acpi_dt_context_destroy(&context);
	mutex_unlock(&provider_lock);
	return error;
}

static void provider_initialize(void){
	mutex_init(&provider_lock,"acpi-dt");
}
KERNEL_CONSTRUCTOR(provider_initialize);

static const acpi_driver_description provider_description={.source=ACPI_DESCRIPTION_PLATFORM,.collect=collect};
INITDATA(provider_description,INITDATA_ACPI_DESCRIPTION,&provider_description);

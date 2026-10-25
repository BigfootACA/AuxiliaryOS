/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SCMI channel: the CPUCP mailbox, its shared memory and the protocol node. */

#include"acpi.h"

#define SCMI_DEVICE_NAME "SCMI"
#define SCMI_MAILBOX_NAME "MBOX"
#define SCMI_SHMEM_PREFIX "SHM"
#define SCMI_SHMEM_SHORT "SH"

static bool scmi_mailbox_published;

static int scmi_next_resource(const void*fdt,const fdt32_t**cells,size_t*remaining,const char*args){
	if(!*remaining)return -FDT_ERR_NOTFOUND;
	int node=acpi_dt_node_by_phandle(fdt,fdt32_to_cpu(*(*cells)++));
	(*remaining)--;
	uint64_t count=0;
	if(node<0||(args&&acpi_dt_get_integer(fdt,node,args,&count))||count>*remaining){
		*remaining=0;
		return -FDT_ERR_BADPHANDLE;
	}
	*cells+=count;
	*remaining-=count;
	return node;
}

bool scmi_acpi_claim_mailbox(acpi_dt_context*context,int node){
	if(scmi_mailbox_published)return false;
	bool named=false,found=false;
	for(int scmi=acpi_dt_next_matching(context,&scmi_acpi,-1);scmi>=0;scmi=acpi_dt_next_matching(context,&scmi_acpi,scmi)){
		int length;
		const fdt32_t*cells=fdt_getprop(context->fdt,scmi,"mboxes",&length);
		if(!cells||length<=0||length%(int)sizeof(*cells))continue;
		named=true;
		size_t remaining=(size_t)length/sizeof(*cells);
		while(remaining)if(scmi_next_resource(context->fdt,&cells,&remaining,"#mbox-cells")==node)found=true;
	}
	if(named&&!found)return false;
	scmi_mailbox_published=true;
	return true;
}

static void scmi_mailbox_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(scmi_acpi_claim_mailbox(context,node))dsdt_add_resource_device(scope,context,node,SCMI_MAILBOX_NAME);
}

static void scmi_shmem_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	char name[5];
	if(!dsdt_device_name(name,SCMI_SHMEM_PREFIX,SCMI_SHMEM_SHORT,index))return;
	dsdt_add_resource_device(scope,context,node,name);
}

static void scmi_prepare(aml_bytes*scope,acpi_dt_context*context){
	scmi_mailbox_published=false;
	for(int scmi=acpi_dt_next_matching(context,&scmi_acpi,-1);scmi>=0;scmi=acpi_dt_next_matching(context,&scmi_acpi,scmi)){
		const char*const properties[]={"mboxes","shmem"};
		for(size_t p=0;p<ARRAY_SIZE(properties);p++){
			int length;
			const fdt32_t*cells=fdt_getprop(context->fdt,scmi,properties[p],&length);
			if(!cells||length<=0||length%(int)sizeof(*cells))continue;
			size_t remaining=(size_t)length/sizeof(*cells);
			while(remaining){
				int node=scmi_next_resource(context->fdt,&cells,&remaining,p?NULL:"#mbox-cells");
				if(node<0||!acpi_dt_is_enabled(context->fdt,node))continue;
				if(!p&&fdt_node_check_compatible(context->fdt,node,"qcom,cpucp-v2"))continue;
				acpi_dt_resource resource={scmi,node,p?scmi_shmem_add:scmi_mailbox_add,0};
				if(acpi_dt_schedule_resource(context,&resource))return;
			}
		}
	}
	/* Shared-memory UIDs retain tree order, independently of phandle order. */
	size_t index=0;
	for(int node=fdt_next_node(context->fdt,-1,NULL);node>=0;node=fdt_next_node(context->fdt,node,NULL))
		for(size_t i=0;i<context->resource_count;i++)
			if(context->resources[i].node==node&&context->resources[i].describe==scmi_shmem_add)
				context->resources[i].index=index++;
}

/* The protocol node refers to the mailbox and the shared memory, so it comes after both. */
static void scmi_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,extra,links;
	size_t count=0,children;
	int node=acpi_dt_next_owned(context,&scmi_acpi,-1);
	if(node<0||!acpi_dt_is_enabled(context->fdt,node))return;
	aml_bytes_init(&extra);
	if(dsdt_add_reference_property(&extra,context,node,"mboxes","#mbox-cells"))count++;
	if(dsdt_add_reference_property(&extra,context,node,"shmem",NULL))count++;
	if(dsdt_add_tree_property(&extra,context->fdt,node,"mbox-names"))count++;
	if(!count){
		acpi_dt_warn("the channel names nothing that was published");
		aml_bytes_free(&extra);
		return;
	}
	aml_bytes_init(&device);
	dsdt_add_tree_hardware_id(&device,context);
	dsdt_add_tree_only_status(&device);
	aml_bytes_init(&links);
	children=dsdt_add_child_nodes(&device,&links,context->fdt,node);
	dsdt_add_device_properties_full(&device,context->fdt,node,&extra,count,&links,children);
	aml_bytes_free(&links);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,SCMI_DEVICE_NAME,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,SCMI_DEVICE_NAME);
	acpi_dt_info("%s with %u reference properties and %u protocols",SCMI_DEVICE_NAME,(unsigned)count,(unsigned)children);
	aml_bytes_free(&device);
	aml_bytes_free(&extra);
}

const driver_acpi_ops scmi_acpi={
	.dt_order=ACPI_DT_SCMI_SHMEM,
	.dt_prepare=scmi_prepare,
	.dt_end=scmi_end,
};

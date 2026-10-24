/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SCMI channel: the CPUCP mailbox, its shared memory and the protocol node. */

#include"../acpi-dt.h"

#define SCMI_DEVICE_NAME "SCMI"
#define SCMI_MAILBOX_NAME "MBOX"
#define SCMI_SHMEM_PREFIX "SHM"
#define SCMI_SHMEM_SHORT "SH"
#define SCMI_MAILBOX_COMPATIBLE "cpucp-mbox"
#define SCMI_SHMEM_COMPATIBLE "arm,scmi-shmem"

static void scmi_add_plain(aml_bytes*scope,acpi_dt_context*context,int node,const char*name){
	aml_bytes device,resources;
	aml_bytes_init(&resources);
	if(dsdt_add_dt_resources(&resources,context->fdt,node)){
		acpi_dt_error("%s cannot be described; not published",fdt_get_name(context->fdt,node,NULL));
		aml_bytes_free(&resources);
		return;
	}
	aml_bytes_init(&device);
	dsdt_add_tree_hardware_id(&device,context);
	dsdt_add_coherency(&device,context->fdt,node);
	dsdt_add_tree_only_status(&device);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	acpi_dt_info("%s is %s",name,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static bool scmi_mailbox_published;

static void scmi_mailbox_begin(aml_bytes*scope,acpi_dt_context*context){
	scmi_mailbox_published=false;
}

/* The mailbox the SCMI channel names; a vendor tree lists other CPUCP mailboxes beside it. */
static bool scmi_names_mailbox(const void*fdt,int node){
	int length,scmi=acpi_dt_find_compatible(fdt,"arm,scmi");
	const uint32_t*mboxes=scmi>=0?fdt_getprop(fdt,scmi,"mboxes",&length):NULL;
	uint32_t phandle=fdt_get_phandle(fdt,node);
	if(!mboxes)return true;
	for(int i=0;i<length/(int)sizeof(uint32_t);i++)if(fdt32_to_cpu(mboxes[i])==phandle)return true;
	return false;
}

static void scmi_mailbox_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	if(scmi_mailbox_published||!scmi_names_mailbox(context->fdt,node))return;
	scmi_add_plain(scope,context,node,SCMI_MAILBOX_NAME);
	scmi_mailbox_published=true;
}

static void scmi_shmem_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	char name[5];
	if(!dsdt_device_name(name,SCMI_SHMEM_PREFIX,SCMI_SHMEM_SHORT,index))return;
	scmi_add_plain(scope,context,node,name);
}

/* The protocol node refers to the mailbox and the shared memory, so it comes after both. */
static void scmi_end(aml_bytes*scope,acpi_dt_context*context,size_t claimed){
	aml_bytes device,extra,links;
	size_t count=0,children;
	int node=acpi_dt_find_compatible(context->fdt,"arm,scmi");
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

static const char*const scmi_mailbox_compatible[]={SCMI_MAILBOX_COMPATIBLE,NULL};
static const char*const scmi_shmem_compatible[]={SCMI_SHMEM_COMPATIBLE,NULL};

const acpi_dt_driver acpi_dt_driver_scmi_mailbox={
	.name="SCMI mailbox",
	.compatible=scmi_mailbox_compatible,
	.begin=scmi_mailbox_begin,
	.add=scmi_mailbox_add,
};

const acpi_dt_driver acpi_dt_driver_scmi_shmem={
	.name="SCMI shared memory",
	.compatible=scmi_shmem_compatible,
	.add=scmi_shmem_add,
	.end=scmi_end,
};

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* FastRPC (ARPC), the NSP manager (NSPM) and the sensors client (SEN1). */

#include<kernel/firmware/acpi-dt.h>
#include<kernel/core/of.h>
static const driver_acpi_ops fastrpc_acpi;
#ifndef ACPI_DT_HOST
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#endif

#define FASTRPC_DEVICE_NAME "ARPC"
#define FASTRPC_HID "QCOMF115"
#define FASTRPC_COMPATIBLE "qcom,fastrpc"
#define FASTRPC_CB "qcom,fastrpc-compute-cb"
#define NSPM_DEVICE_NAME "NSPM"
#define NSPM_PATH "\\_SB.NSPM"
#define NSPM_HID "QCOMF116"
#define NSPM_DOMAIN "cdsp"
#define SENSORS_DEVICE_NAME "SEN1"
#define SENSORS_HID "QCOMF18D"
#define SENSORS_ADSP "adsp-pas"
#define SENSORS_IPC_ROUTER "\\_SB.IPC0"
#define SENSORS_FASTRPC "\\_SB.ARPC"

static const uint8_t fastrpc_sensors_pld[]={
	0x82,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x04,0x1c,0x00,0x00,0x00,0x00,0x00,0x00,
	0xff,0xff,0xff,0xff,
};

static const char*const fastrpc_fixed_dependencies[]={DSDT_SYSTEM_BUS ".GLNK",DSDT_SYSTEM_BUS ".SCM0"};

static void fastrpc_add_sensors(aml_bytes*scope,acpi_dt_context*context){
	const char*dependencies[3];
	aml_bytes device,pld,package;
	int node;
	dependencies[1]=NULL;
	for(node=fdt_next_node(context->fdt,-1,NULL);node>=0;node=fdt_next_node(context->fdt,node,NULL)){
		if(!acpi_dt_compatible_contains(context->fdt,node,SENSORS_ADSP)||!acpi_dt_is_enabled(context->fdt,node))continue;
		dependencies[1]=acpi_namespace_lookup(&context->namespace,node);
		if(dependencies[1])break;
	}
	if(!dependencies[1]){
		acpi_dt_warn("no published ADSP; %s not published",SENSORS_DEVICE_NAME);
		return;
	}
	dependencies[0]=SENSORS_IPC_ROUTER;
	dependencies[2]=SENSORS_FASTRPC;
	aml_bytes_init(&pld);
	aml_gen_buffer(&pld,fastrpc_sensors_pld,sizeof(fastrpc_sensors_pld));
	aml_bytes_init(&package);
	aml_gen_package(&package,1,&pld);
	aml_bytes_free(&pld);
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(context->fdt,SENSORS_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	aml_gen_name_bytes(&device,"_PLD",&package);
	aml_gen_device(scope,SENSORS_DEVICE_NAME,&device);
	acpi_dt_info("%s is %s (on %s)",SENSORS_DEVICE_NAME,dsdt_soc_hid(context->fdt,SENSORS_HID).text,dependencies[1]);
	aml_bytes_free(&device);
	aml_bytes_free(&package);
}

/* The SMMU the first compute context bank is behind. */
static int fastrpc_smmu(const void*fdt,int node){
	const fdt32_t*cell;
	int child,length;
	fdt_for_each_subnode(child,fdt,node){
		if(!acpi_dt_is_compatible(fdt,child,FASTRPC_CB))continue;
		cell=fdt_getprop(fdt,child,"iommus",&length);
		if(cell&&length>=(int)sizeof(*cell))return of_node_offset_by_phandle(fdt,fdt32_to_cpu(*cell));
	}
	return -1;
}

static void fastrpc_add_nspm(aml_bytes*scope,acpi_dt_context*context){
	const char*dependencies[1+ARRAY_SIZE(fastrpc_fixed_dependencies)];
	const char*label;
	aml_bytes device;
	int node,smmu;
	for(
		node=acpi_dt_next_owned(context,&fastrpc_acpi,-1);node>=0;
		node=acpi_dt_next_owned(context,&fastrpc_acpi,node)
	){
		if(!acpi_dt_is_enabled(context->fdt,node))continue;
		label=fdt_getprop(context->fdt,node,"label",NULL);
		if(!label||strcmp(label,NSPM_DOMAIN))continue;
		smmu=fastrpc_smmu(context->fdt,node);
		dependencies[0]=smmu>=0?acpi_namespace_lookup(&context->namespace,smmu):NULL;
		if(dependencies[0])break;
	}
	if(node<0||!dependencies[0]){
		acpi_dt_warn("no %s fastrpc domain with a published SMMU",NSPM_DOMAIN);
		return;
	}
	for(size_t i=0;i<ARRAY_SIZE(fastrpc_fixed_dependencies);i++)dependencies[1+i]=fastrpc_fixed_dependencies[i];
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(context->fdt,NSPM_HID).text);
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	aml_gen_device(scope,NSPM_DEVICE_NAME,&device);
	aml_bytes_free(&device);
	if(context->smmus.unmapped_count<ACPI_SMMU_UNMAPPED_MAX)context->smmus.unmapped[context->smmus.unmapped_count++]=NSPM_PATH;
	acpi_dt_info(
		"%s is %s (%s, SMMU %s)",NSPM_DEVICE_NAME,dsdt_soc_hid(context->fdt,NSPM_HID).text,
		fdt_get_name(context->fdt,node,NULL),dependencies[0]
	);
}

static void fastrpc_end(aml_bytes*scope,acpi_dt_context*context,size_t count){
	const char*dependencies[1+ARRAY_SIZE(fastrpc_fixed_dependencies)];
	aml_bytes device;
	int node,smmu;
	if(!count)return;
	dependencies[0]=NULL;
	for(
		node=acpi_dt_next_owned(context,&fastrpc_acpi,-1);node>=0;
		node=acpi_dt_next_owned(context,&fastrpc_acpi,node)
	){
		if(!acpi_dt_is_enabled(context->fdt,node))continue;
		smmu=fastrpc_smmu(context->fdt,node);
		dependencies[0]=smmu>=0?acpi_namespace_lookup(&context->namespace,smmu):NULL;
		if(dependencies[0])break;
		acpi_dt_warn("%s has no published SMMU",fdt_get_name(context->fdt,node,NULL));
	}
	if(!dependencies[0])return;
	for(size_t i=0;i<ARRAY_SIZE(fastrpc_fixed_dependencies);i++)dependencies[1+i]=fastrpc_fixed_dependencies[i];
	aml_bytes_init(&device);
	aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(context->fdt,FASTRPC_HID).text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",0);
	dsdt_add_dependencies(&device,dependencies,ARRAY_SIZE(dependencies));
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,FASTRPC_DEVICE_NAME,&device);
	acpi_dt_info(
		"%s is %s (%s, SMMU %s)",FASTRPC_DEVICE_NAME,dsdt_soc_hid(context->fdt,FASTRPC_HID).text,
		fdt_get_name(context->fdt,node,NULL),dependencies[0]
	);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,FASTRPC_DEVICE_NAME);
	aml_bytes_free(&device);
	fastrpc_add_nspm(scope,context);
	fastrpc_add_sensors(scope,context);
}

static const driver_acpi_ops fastrpc_acpi={
	.dt_order=ACPI_DT_FASTRPC,
	.dt_end=fastrpc_end,
};

static of_match fastrpc_matches[]={
	{FASTRPC_COMPATIBLE,NULL},{NULL,NULL},
};

ACPI_DRIVER_HOST(fastrpc_acpi,fastrpc_matches,true);
#ifndef ACPI_DT_HOST
static driver fastrpc_driver={
	.id="qcom-fastrpc",
	.name="Qualcomm FastRPC",
	.of=fastrpc_matches,
	.acpi=&fastrpc_acpi,
	.features={.describe_only=true},
};
REGISTER_DRIVER(fastrpc_driver);
#endif

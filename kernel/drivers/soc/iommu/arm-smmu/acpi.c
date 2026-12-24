/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* ARM SMMUv1/v2 (MMUn), recorded for IORT and published in the DSDT. */

#include<kernel/firmware/acpi-dt.h>
#include<kernel/firmware/acpi-csrt.h>

extern const csrt_platform acpi_csrt_sm8750;

#define SMMU_DEVICE_PREFIX "MMU"
#define SMMU_DEVICE_SHORT "MM"
#define SMMU_HID "QCOMF114"
#define SMMU_DEPENDENCY DSDT_SYSTEM_BUS ".PEP0"
#define SMMU_POWERED_COMPATIBLE "qcom,adreno-smmu"
#define IORT_SMMU_MODEL_V1 0x0
#define IORT_SMMU_MODEL_V2 0x1
#define IORT_SMMU_MODEL_MMU400 0x2
#define IORT_SMMU_MODEL_MMU500 0x3
#define IORT_SMMU_MODEL_MMU401 0x4

static const struct{
	const char*compatible;
	uint32_t model;
}smmu_models[]={
	{"arm,mmu-500",IORT_SMMU_MODEL_MMU500},
	{"arm,mmu-401",IORT_SMMU_MODEL_MMU401},
	{"arm,mmu-400",IORT_SMMU_MODEL_MMU400},
	{"arm,smmu-v2",IORT_SMMU_MODEL_V2},
	{"arm,smmu-v1",IORT_SMMU_MODEL_V1},
};

static void smmu_begin(aml_bytes*scope,acpi_dt_context*context){
	if(acpi_dt_is_compatible(context->fdt,0,acpi_csrt_sm8750.soc))context->csrt=&acpi_csrt_sm8750;
	context->smmus.count=0;
	context->smmus.published=0;
}

static void smmu_publish(aml_bytes*scope,acpi_dt_context*context,int node,const acpi_dt_smmu*smmu){
	aml_bytes device,resources;
	uint32_t gsis[UINT8_MAX];
	size_t count;
	char name[5];
	if(fdt_getprop(context->fdt,node,"power-domains",NULL)&&!acpi_dt_is_compatible(context->fdt,node,SMMU_POWERED_COMPATIBLE)){
		acpi_dt_info("%s sits in a power domain; not published",fdt_get_name(context->fdt,node,NULL));
		return;
	}
	if(!dsdt_device_name(name,SMMU_DEVICE_PREFIX,SMMU_DEVICE_SHORT,context->smmus.published))return;
	for(count=0;count<smmu->context_count&&count<ARRAY_SIZE(gsis);count++)
		if(acpi_dt_get_interrupt(context->fdt,node,smmu->global_count+count,gsis+count,NULL))break;
	aml_bytes_init(&resources);
	if(dsdt_add_registers(&resources,context->fdt,node)){
		aml_bytes_free(&resources);
		return;
	}
	if(count)aml_gen_rd_interrupt(&resources,AML_RD_INT_CONSUMER,gsis,count);
	aml_bytes_init(&device);
	dsdt_hid hid=dsdt_soc_hid(context->fdt,SMMU_HID);
	aml_gen_name_string8(&device,"_HID",hid.text);
	aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(&device,"_UID",context->smmus.published);
	dsdt_add_dependency(&device,SMMU_DEPENDENCY);
	dsdt_add_coherency(&device,context->fdt,node);
	aml_gen_current_resources(&device,&resources);
	dsdt_add_tree_compatible_id(&device);
	dsdt_add_device_properties(&device,context->fdt,node);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,name,&device);
	acpi_dt_info("%s is %s (%s, %u context interrupts)",name,hid.text,fdt_get_name(context->fdt,node,NULL),(unsigned)count);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,name);
	context->smmus.published++;
	aml_bytes_free(&device);
	aml_bytes_free(&resources);
}

static void smmu_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	uint64_t value;
	size_t which;
	if(context->smmus.count>=ACPI_SMMU_MAX)return;
	acpi_dt_smmu*smmu=&context->smmus.entries[context->smmus.count];
	memset(smmu,0,sizeof(*smmu));
	for(which=0;which<ARRAY_SIZE(smmu_models);which++)if(acpi_dt_is_compatible(context->fdt,node,smmu_models[which].compatible)){
		smmu->model=smmu_models[which].model;
		break;
	}
	if(which==ARRAY_SIZE(smmu_models))return;
	if(acpi_dt_get_reg(context->fdt,node,0,&smmu->base,&smmu->span)){
		acpi_dt_warn("%s has no register window; skipped",fdt_get_name(context->fdt,node,NULL));
		return;
	}
	smmu->node=node;
	smmu->phandle=fdt_get_phandle(context->fdt,node);
	if(acpi_dt_get_integer(context->fdt,node,"#iommu-cells",&smmu->iommu_cells))smmu->iommu_cells=ACPI_SMMU_CELLS_MAX+1;
	smmu->global_count=1;
	if(!acpi_dt_get_integer(context->fdt,node,"#global-interrupts",&value))smmu->global_count=(uint32_t)value;
	size_t interrupts=acpi_dt_interrupt_count(context->fdt,node);
	if(interrupts<smmu->global_count){
		acpi_dt_warn(
			"%s declares %u interrupts but %u global ones; skipped",
			fdt_get_name(context->fdt,node,NULL),(unsigned)interrupts,smmu->global_count
		);
		return;
	}
	smmu->context_count=(uint32_t)interrupts-smmu->global_count;
	smmu->coherent_walk=acpi_dt_is_coherent(context->fdt,node);
	context->smmus.count++;
	if(!fdt_getprop(context->fdt,node,"power-domains",NULL))smmu_publish(scope,context,node,smmu);
}

/* Powered SMMUs go last, after the always-on ones took the low names. */
static void smmu_end(aml_bytes*scope,acpi_dt_context*context,size_t count){
	for(size_t i=0;i<context->smmus.count;i++){
		if(!fdt_getprop(context->fdt,context->smmus.entries[i].node,"power-domains",NULL))continue;
		smmu_publish(scope,context,context->smmus.entries[i].node,context->smmus.entries+i);
	}
}


const driver_acpi_ops arm_smmu_acpi={
	.dt_order=ACPI_DT_SMMU,
	.dt_begin=smmu_begin,
	.dt_describe=smmu_add,
	.dt_end=smmu_end,
};

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Inter-processor communication stack (RPEN, GLNK, IPC0, PDSR, TFTP, SSDD, QDIG), anchored on SMEM. */

#include<kernel/firmware/acpi-dt.h>

#define MPROC_STA_PRESENT 0x0f
#define MPROC_GLNK 1
#define DEPENDS(list) list,ARRAY_SIZE(list)

static const char*const mproc_glnk_dependencies[]={"\\_SB.IPCC","\\_SB.RPEN"};
static const char*const mproc_ipc0_dependencies[]={"\\_SB.GLNK"};
static const char*const mproc_pdsr_dependencies[]={"\\_SB.PEP0","\\_SB.GLNK","\\_SB.IPC0"};
static const char*const mproc_tftp_dependencies[]={"\\_SB.IPC0"};
static const char*const mproc_ssdd_dependencies[]={"\\_SB.GLNK","\\_SB.PDSR","\\_SB.TFTP"};
static const char*const mproc_qdig_dependencies[]={"\\_SB.GLNK","\\_SB.IPC0"};

static const struct{
	const char*name;
	const char*hid;
	bool has_uid;
	const char*const*dependencies;
	size_t dependency_count;
}mproc_devices[]={
	{"RPEN","QCOMF108",false,NULL,0},
	{"GLNK","QCOMF109",true,DEPENDS(mproc_glnk_dependencies)},
	{"IPC0","QCOMF10A",false,DEPENDS(mproc_ipc0_dependencies)},
	{"PDSR","QCOMF110",false,DEPENDS(mproc_pdsr_dependencies)},
	{"TFTP","QCOMF111",false,DEPENDS(mproc_tftp_dependencies)},
	{"SSDD","QCOMF10F",false,DEPENDS(mproc_ssdd_dependencies)},
	{"QDIG","QCOMF11E",false,DEPENDS(mproc_qdig_dependencies)},
};

static void mproc_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device;
	dsdt_hid hids[ARRAY_SIZE(mproc_devices)];
	if(index)return;
	for(size_t i=0;i<ARRAY_SIZE(mproc_devices);i++){
		aml_bytes_init(&device);
		if(mproc_devices[i].dependency_count)
			dsdt_add_dependencies(&device,mproc_devices[i].dependencies,mproc_devices[i].dependency_count);
		hids[i]=dsdt_soc_hid(context->fdt,mproc_devices[i].hid);
		aml_gen_name_string8(&device,"_HID",hids[i].text);
		aml_gen_alias(&device,"\\_SB.PSUB","_SUB");
		if(mproc_devices[i].has_uid)aml_gen_name_integer(&device,"_UID",0);
		aml_gen_name_integer(&device,"_STA",MPROC_STA_PRESENT);
		aml_gen_device(scope,mproc_devices[i].name,&device);
		aml_bytes_free(&device);
	}
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,mproc_devices[MPROC_GLNK].name);
	acpi_dt_info(
		"%s %s, %s %s, %s %s, %s %s, %s %s, %s %s, %s %s (%s)",
		mproc_devices[0].name,hids[0].text,mproc_devices[1].name,hids[1].text,
		mproc_devices[2].name,hids[2].text,mproc_devices[3].name,hids[3].text,
		mproc_devices[4].name,hids[4].text,mproc_devices[5].name,hids[5].text,
		mproc_devices[6].name,hids[6].text,fdt_get_name(context->fdt,node,NULL)
	);
}


extern void qcom_acpi_globals(aml_bytes*scope,acpi_dt_context*context);
#ifndef ACPI_DT_HOST
extern void qcom_smem_acpi_services(acpi_dt_services*services);
#endif

const driver_acpi_ops qcom_smem_acpi={
	.dt_order=ACPI_DT_MPROC,
	#ifndef ACPI_DT_HOST
	.dt_services=qcom_smem_acpi_services,
	#endif
	.dt_prepare=qcom_acpi_globals,
	.dt_describe=mproc_add,
};

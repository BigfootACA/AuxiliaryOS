/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Secure channel manager (SCM0) and the TrustZone-backed service devices. */

#include"../acpi-dt.h"

#define SCM_DEVICE_NAME "SCM0"
#define SCM_HID "QCOMF105"
#define SCM_DEPENDENCY "\\_SB.PEP0"
#define SCM_STA_PRESENT 0x0f

#define TREE_DEVICE_NAME "TREE"
#define TREE_HID "QCOMF10D"

#define TLOG_DEVICE_NAME "TLOG"
#define TLOG_HID "QCOMF11F"

#define SOCP_DEVICE_NAME "SOCP"
#define SOCP_HID "QCOMF171"
#define SOCP_STORAGE "\\_SB.STOR"
#define QSSV_DEVICE_NAME "QSSV"
#define QSSV_HID "QCOMF173"
#define QSSV_CHIP_FAMILY "\\_SB.SDFE"

/* _HID, _SUB, _UID and _STA, which every device here starts with. */
static void scm_identify(aml_bytes*device,const char*hid){
	aml_gen_name_string8(device,"_HID",hid);
	aml_gen_alias(device,"\\_SB.PSUB","_SUB");
	aml_gen_name_integer(device,"_UID",0);
	aml_gen_name_integer(device,"_STA",SCM_STA_PRESENT);
}

static void scm_add_socp(aml_bytes*scope){
	aml_bytes device;
	aml_bytes_init(&device);
	scm_identify(&device,SOCP_HID);
	aml_gen_alias(&device,SOCP_STORAGE,"STOR");
	aml_gen_alias(&device,SOCP_STORAGE,SOCP_DEVICE_NAME);
	aml_gen_device(scope,SOCP_DEVICE_NAME,&device);
	aml_bytes_free(&device);
	acpi_dt_info("%s is %s",SOCP_DEVICE_NAME,SOCP_HID);
}

static void scm_add_soc_service(aml_bytes*scope){
	aml_bytes device;
	aml_bytes_init(&device);
	scm_identify(&device,QSSV_HID);
	aml_gen_alias(&device,QSSV_CHIP_FAMILY,"SDFE");
	aml_gen_device(scope,QSSV_DEVICE_NAME,&device);
	aml_bytes_free(&device);
	acpi_dt_info("%s is %s",QSSV_DEVICE_NAME,QSSV_HID);
}

static void scm_add_plain(aml_bytes*scope,const char*name,const char*hid){
	aml_bytes device;
	aml_bytes_init(&device);
	scm_identify(&device,hid);
	aml_gen_device(scope,name,&device);
	aml_bytes_free(&device);
	acpi_dt_info("%s is %s",name,hid);
}

static void scm_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device;
	if(index)return;
	aml_bytes_init(&device);
	scm_identify(&device,SCM_HID);
	dsdt_add_dependency(&device,SCM_DEPENDENCY);
	dsdt_add_tree_path(&device,context->fdt,node);
	aml_gen_device(scope,SCM_DEVICE_NAME,&device);
	acpi_namespace_record(&context->namespace,node,DSDT_SYSTEM_BUS,SCM_DEVICE_NAME);
	acpi_dt_info("%s is %s (%s)",SCM_DEVICE_NAME,SCM_HID,fdt_get_name(context->fdt,node,NULL));
	aml_bytes_free(&device);
	scm_add_plain(scope,TREE_DEVICE_NAME,TREE_HID);
	scm_add_plain(scope,TLOG_DEVICE_NAME,TLOG_HID);
	scm_add_socp(scope);
	scm_add_soc_service(scope);
}

static const char*const scm_compatible[]={"qcom,scm",NULL};

const acpi_dt_driver acpi_dt_driver_scm={
	.name="SCM",
	.compatible=scm_compatible,
	.add=scm_add,
};

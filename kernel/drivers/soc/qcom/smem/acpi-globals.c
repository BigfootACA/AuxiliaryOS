/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/firmware/acpi-dt.h>

#define DSDT_UNSET_32 0xffffffffULL
#define DSDT_UNSET_64 0x0000000fffffffffULL

static uint64_t socinfo_address(acpi_dt_context*context,uint64_t unset){
	uint64_t address;
	if(!context->services.socinfo||context->services.socinfo(context->services.context,&address))return unset;
	return address;
}

static uint64_t chip_version(acpi_dt_context*context,uint64_t unset){
	uint32_t version;
	if(!context->services.chip_version||context->services.chip_version(context->services.context,&version))return unset;
	return version;
}

static uint64_t chip_version_major(acpi_dt_context*context,uint64_t unset){
	uint64_t version=chip_version(context,DSDT_UNSET_32);
	return version==DSDT_UNSET_32?unset:(version>>16)&0xffff;
}

static uint64_t chip_version_minor(acpi_dt_context*context,uint64_t unset){
	uint64_t version=chip_version(context,DSDT_UNSET_32);
	return version==DSDT_UNSET_32?unset:version&0xffff;
}

static uint64_t chip_family(acpi_dt_context*context,uint64_t unset){
	uint32_t family;
	if(!context->services.chip_family||context->services.chip_family(context->services.context,&family))return unset;
	return family;
}

#define FLASH_NOR 1
#define FLASH_SPI 6
#define FLASH_UFS 8
#define FLASH_QSPI_UFS 27
#define FLASH_QSPI_NVME 28
#define STOR_NVME 0
#define STOR_UFS 1
#define STOR_NORUFS 3

static const struct{
	uint32_t flash;
	uint64_t storage;
}boot_storage[]={
	{FLASH_QSPI_UFS,STOR_NORUFS},
	{FLASH_SPI,STOR_NVME},
	{FLASH_NOR,STOR_NVME},
	{FLASH_QSPI_NVME,STOR_NVME},
	{FLASH_UFS,STOR_UFS},
};

static uint64_t boot_device(acpi_dt_context*context,uint64_t unset){
	uint32_t flash;
	if(!context->services.boot_device||context->services.boot_device(context->services.context,&flash))return unset;
	for(size_t i=0;i<ARRAY_SIZE(boot_storage);i++)if(boot_storage[i].flash==flash)return boot_storage[i].storage;
	acpi_dt_warn("boot device %u not recognised; STOR left unset",flash);
	return unset;
}

/* SOSI must stay QWord-encoded: the chip info library scans the DSDT for it. */
static const struct{
	const char*name;
	uint64_t value;
	uint64_t(*resolve)(acpi_dt_context*context,uint64_t unset);
}globals[]={
	{"SOID",DSDT_UNSET_32,NULL},
	{"STOR",0xabcabcabULL,boot_device},
	{"SIDV",DSDT_UNSET_32,chip_version},
	{"SVMJ",0xffffULL,chip_version_major},
	{"SVMI",0xffffULL,chip_version_minor},
	{"SDFE",0xffffULL,chip_family},
	{"SIDM",DSDT_UNSET_64,NULL},
	{"SUFS",DSDT_UNSET_32,NULL},
	{"PUS3",DSDT_UNSET_32,NULL},
	{"SUS3",DSDT_UNSET_32,NULL},
	{"SIDT",DSDT_UNSET_32,NULL},
	{"SOSN",0xaaaaaaaabbbbbbbbULL,NULL},
	{"PLST",DSDT_UNSET_32,NULL},
	{"EMUL",DSDT_UNSET_32,NULL},
	{"SJTG",DSDT_UNSET_32,NULL},
	{"RMTB",0xaaaaaaaaULL,NULL},
	{"RMTX",0xbbbbbbbbULL,NULL},
	{"RFMB",0xccccccccULL,NULL},
	{"RFMS",0xddddddddULL,NULL},
	{"RFAB",0xeeeeeeeeULL,NULL},
	{"RFAS",0x77777777ULL,NULL},
	{"TCMA",0xdeadbeefULL,NULL},
	{"TCML",0xbeefdeadULL,NULL},
	{"SOSI",0xdeadbeefffffffffULL,socinfo_address},
	{"DPP0",0,NULL},
	{"CCST",0,NULL},
	{"HSFL",0,NULL},
	{"QUFN",0,NULL},
	{"PEPI",0,NULL},
};

static const struct{
	const char*name;
	const char*value;
}global_strings[]={
	{"PSUB","QCOM0000"},
	{"SIDS","000000000000000"},
	{"SFES","000000000000000"},
};

void qcom_acpi_globals(aml_bytes*scope,acpi_dt_context*context){
	for(size_t i=0;i<ARRAY_SIZE(global_strings);i++)aml_gen_name_string8(scope,global_strings[i].name,global_strings[i].value);
	for(size_t i=0;i<ARRAY_SIZE(globals);i++){
		if(globals[i].resolve)aml_gen_name_qword(scope,globals[i].name,globals[i].resolve(context,globals[i].value));
		else aml_gen_name_integer(scope,globals[i].name,globals[i].value);
	}
}

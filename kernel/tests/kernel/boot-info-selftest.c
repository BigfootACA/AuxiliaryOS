/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "boot-info-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/core/boot-info.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/firmware/acpi.h>
#include<kernel/mm/memory.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>

#define FIXTURE_SIZE 4096U
#define FIXTURE_XSDT 64U
#define FIXTURE_FADT 128U
#define FIXTURE_DSDT 320U
#define FADT_SIZE 148U

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void fixture_checksum(uint8_t*table,size_t length){
	uint8_t sum=0;
	table[9]=0;
	for(size_t i=0;i<length;i++)sum+=table[i];
	table[9]=(uint8_t)-sum;
}

static uint64_t fixture_create(uint8_t*bytes){
	acpi_header*header;
	acpi_rsdp*rsdp=(void*)bytes;
	memzero(bytes,FIXTURE_SIZE);
	uint64_t physical=mm_virt_to_phys((uintn_t)bytes);
	memcpy(rsdp->signature,"RSD PTR ",8);
	rsdp->revision=2;
	rsdp->length=sizeof(acpi_rsdp);
	rsdp->xsdt=physical+FIXTURE_XSDT;
	uint8_t sum=0;
	for(size_t i=0;i<offsetof(acpi_rsdp,length);i++)sum+=bytes[i];
	rsdp->checksum=(uint8_t)-sum;
	sum=0;
	for(size_t i=0;i<sizeof(acpi_rsdp);i++)sum+=bytes[i];
	rsdp->extended_checksum=(uint8_t)-sum;

	uint8_t*xsdt=bytes+FIXTURE_XSDT;
	header=(void*)xsdt;
	memcpy(header->signature,"XSDT",4);
	header->length=sizeof(acpi_header)+sizeof(uint64_t);
	header->revision=2;
	uint64_t fadt=physical+FIXTURE_FADT;
	memcpy(xsdt+sizeof(acpi_header),&fadt,sizeof(fadt));
	fixture_checksum(xsdt,header->length);

	uint8_t*fadt_table=bytes+FIXTURE_FADT;
	header=(void*)fadt_table;
	memcpy(header->signature,"FACP",4);
	header->length=FADT_SIZE;
	header->revision=6;
	uint32_t dsdt32=(uint32_t)(physical+FIXTURE_DSDT);
	uint64_t dsdt64=physical+FIXTURE_DSDT;
	memcpy(fadt_table+40,&dsdt32,sizeof(dsdt32));
	memcpy(fadt_table+140,&dsdt64,sizeof(dsdt64));
	fixture_checksum(fadt_table,FADT_SIZE);

	uint8_t*dsdt=bytes+FIXTURE_DSDT;
	header=(void*)dsdt;
	memcpy(header->signature,"DSDT",4);
	header->length=sizeof(acpi_header);
	header->revision=2;
	fixture_checksum(dsdt,header->length);
	return physical;
}

static void*tree_create(bool hardware,bool transport,bool xen){
	void*tree=calloc(1,4096);
	if(!tree)return NULL;
	if(fdt_create_empty_tree(tree,4096))goto fail;
	if(fdt_add_subnode(tree,0,"chosen")<0)goto fail;
	if(hardware&&fdt_add_subnode(tree,0,"soc")<0)goto fail;
	if(xen){
		int node=fdt_add_subnode(tree,0,"hypervisor");
		if(node<0||fdt_setprop_string(tree,node,"compatible","xen,xen"))goto fail;
	}
	if(transport&&fdt_setprop(tree,0,"auxiliaryos,transport-only","",1))goto fail;
	return tree;
fail:
	free(tree);
	return NULL;
}

struct select_case{
	const char*name;
	const char*cmdline;
	void*tree;
	uint64_t root;
	int result;
	uint32_t source;
	bool acpi_error;
};

static void select_cases(uint64_t valid,uint64_t invalid,void*hardware,void*stub,void*transport){
	const struct select_case cases[]={
		{"DT-only", "",hardware,0,0,BOOT_SOURCE_DT,false},
		{"ACPI-only","",stub,valid,0,BOOT_SOURCE_ACPI,false},
		{"both-default","",hardware,valid,0,BOOT_SOURCE_DT,false},
		{"acpi=on","acpi=on",hardware,valid,0,BOOT_SOURCE_ACPI,false},
		{"acpi=force","acpi=force",hardware,valid,0,BOOT_SOURCE_ACPI,false},
		{"acpi=off","acpi=off",hardware,valid,0,BOOT_SOURCE_DT,false},
		{"invalid-force","acpi=force",hardware,invalid,0,BOOT_SOURCE_ACPI,true},
		{"invalid-on","acpi=on",hardware,invalid,0,BOOT_SOURCE_DT,false},
		{"invalid-auto","",hardware,invalid,0,BOOT_SOURCE_DT,false},
		{"invalid-no-dt","acpi=on",stub,invalid,EINVAL,BOOT_SOURCE_NONE,false},
		{"off-no-dt","acpi=off",stub,valid,ENOENT,BOOT_SOURCE_NONE,false},
		{"stub-no-acpi","",stub,0,EINVAL,BOOT_SOURCE_NONE,false},
		{"transport-acpi","",transport,valid,0,BOOT_SOURCE_ACPI,false},
		{"transport-no-acpi","",transport,0,EINVAL,BOOT_SOURCE_NONE,false},
		{"force-no-source","acpi=force",NULL,0,0,BOOT_SOURCE_ACPI,true},
	};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		const struct select_case*item=cases+i;
		boot_info_reset();
		boot_info.dt_kind=BOOT_DT_NONE;
		boot_info.source=BOOT_SOURCE_NONE;
		fdt_virt_address=item->tree;
		cmdline_set(item->cmdline,0);
		if(item->root)boot_info_set_acpi(item->root,2,BOOT_ACPI_ORIGIN_EFI_20);
		int error=boot_info_select();
		bool success=item->result?error==item->result:error==0;
		success=success&&boot_info.source==item->source;
		success=success&&(!!boot_info.acpi_error==item->acpi_error);
		check(success,item->name);
	}
}

static int boot_info_selftest(void){
	uint8_t*fixture=NULL;
	void*hardware=NULL,*stub=NULL,*transport=NULL,*xen=NULL;
	struct boot_info saved_info=boot_info;
	void*saved_fdt=fdt_virt_address;
	char saved_cmdline[CMDLINE_VALUE_MAX];
	uint64_t valid,invalid;
	passed=failed=0;
	cmdline_copy(saved_cmdline,sizeof(saved_cmdline));
	fixture=calloc(1,FIXTURE_SIZE);
	hardware=tree_create(true,false,false);
	stub=tree_create(false,false,false);
	transport=tree_create(false,true,false);
	xen=tree_create(false,false,true);
	if(!check(fixture&&hardware&&stub&&transport&&xen,"allocate fixtures"))goto done;
	valid=fixture_create(fixture);
	invalid=valid+1024;
	fdt_virt_address=hardware;
	check(boot_info_dt_is_hardware(of_path_offset(hardware,"/")),"a populated tree is hardware");
	fdt_virt_address=stub;
	check(!boot_info_dt_is_hardware(of_path_offset(stub,"/")),"a chosen-only tree is a stub");
	fdt_virt_address=transport;
	check(!boot_info_dt_is_hardware(of_path_offset(transport,"/")),"a transport-only tree is a stub");
	fdt_virt_address=xen;
	check(!boot_info_dt_is_hardware(of_path_offset(xen,"/")),"a Xen hypervisor tree is a stub");
	select_cases(valid,invalid,hardware,stub,transport);
done:
	boot_info=saved_info;
	fdt_virt_address=saved_fdt;
	cmdline_set(saved_cmdline,0);
	free(xen);
	free(transport);
	free(stub);
	free(hardware);
	free(fixture);
	log_info("boot info self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(boot_info,"boot-info","Firmware source selection and ACPI failure handling",boot_info_selftest,SELFTEST_DEFAULT);

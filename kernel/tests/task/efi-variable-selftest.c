/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-variable-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<efi/efi_string.h>
#include<kernel/core/log.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/firmware/efi-variable.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static int efi_variable_selftest(void){
	static const char16 first_name[]=L"TestVariable";
	static const char16 second_name[]=L"SecondVariable";
	static const efi_guid vendor={0x83f7d7c0,0x7d0a,0x4f1c,{0x8e,0x24,0x51,0x42,0x3c,0x4d,0xb1,0x01}};
	static const uint8_t first_data[]={0x10,0x20,0x30};
	static const uint8_t append_data[]={0x40,0x50};
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_domain*foreign=efi_domain_create(6,EFI_EXECUTION_EL0);
	uintn_t input=0,append=0,output=0;
	uintn_t size;
	uint32_t attributes=0;
	uint8_t readback[sizeof(first_data)+sizeof(append_data)]={0};
	char16 next_name[32]={0};
	efi_guid next_guid={0};
	passed=failed=0;
	check(domain&&foreign,"create independent variable stores");
	if(!domain||!foreign)goto done;
	check(
		efi_domain_allocate_pool(domain,efi_bs_data,sizeof(first_data),&input)==EFI_SUCCESS&&
		efi_domain_allocate_pool(domain,efi_bs_data,sizeof(append_data),&append)==EFI_SUCCESS&&
		efi_domain_allocate_pool(domain,efi_bs_data,sizeof(readback),&output)==EFI_SUCCESS,
		"allocate guest buffers for variable service calls"
	);
	if(!input||!append||!output)goto done;
	memcpy((void*)mm_phys_to_virt(input),first_data,sizeof(first_data));
	memcpy((void*)mm_phys_to_virt(append),append_data,sizeof(append_data));
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,
			sizeof(first_data),(void*)input)==EFI_SUCCESS,
		"create a volatile EFI variable");
	size=0;
	check(
		efi_variable_get(domain,first_name,&vendor,&attributes,&size,NULL)==EFI_BUFFER_TOO_SMALL&&
		size==sizeof(first_data)&&attributes==EFI_VARIABLE_BOOTSERVICE_ACCESS,
		"GetVariable reports size and attributes before copying");
	size=sizeof(readback);
	check(
		!efi_variable_get(domain,first_name,&vendor,&attributes,&size,(void*)output)&&
		size==sizeof(first_data)&&!memcmp((void*)mm_phys_to_virt(output),first_data,sizeof(first_data)),
		"GetVariable copies data into the owning Runtime");
	size=sizeof(readback);
	check(
		efi_variable_get(foreign,first_name,&vendor,NULL,&size,(void*)output)==EFI_NOT_FOUND,
		"a foreign Runtime cannot read another Runtime's variables");
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_APPEND_WRITE,
			sizeof(append_data),(void*)append)==EFI_SUCCESS,
		"APPEND_WRITE extends an existing variable transactionally");
	size=sizeof(readback);
	check(
		!efi_variable_get(domain,first_name,&vendor,NULL,&size,(void*)output)&&size==sizeof(readback)&&
		!memcmp((void*)mm_phys_to_virt(output),first_data,sizeof(first_data))&&
		!memcmp((uint8_t*)mm_phys_to_virt(output)+sizeof(first_data),append_data,sizeof(append_data)),
		"appended variable data remains ordered and bounded");
	check(
		efi_variable_set(domain,second_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,
			sizeof(first_data),(void*)input)==EFI_SUCCESS,
		"create a second variable for enumeration");
	size=sizeof(next_name);
	check(
		!efi_variable_next(domain,&size,next_name,&next_guid)&&!ustrcmp(next_name,first_name)&&
		!memcmp(&next_guid,&vendor,sizeof(vendor)),
		"GetNextVariableName returns the first variable");
	check(
		efi_variable_set(domain,first_name,&vendor,0,0,NULL)==EFI_SUCCESS,
		"zero-sized SetVariable deletes a variable without access attributes");
	size=sizeof(readback);
	check(
		efi_variable_get(domain,first_name,&vendor,NULL,&size,(void*)output)==EFI_NOT_FOUND,
		"deleted variables are no longer visible");
	check(
		efi_variable_set(domain,second_name,&vendor,0,0,NULL)==EFI_SUCCESS,
		"delete the remaining variable");
	done:
	if(domain){
		if(input)efi_domain_free_pool(domain,input);
		if(append)efi_domain_free_pool(domain,append);
		if(output)efi_domain_free_pool(domain,output);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
	log_info("EFI variable self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_variable,"efi-variable","EFI Runtime variable service self test",efi_variable_selftest,SELFTEST_DEFAULT);

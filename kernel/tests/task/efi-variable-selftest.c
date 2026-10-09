/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-variable-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<efi/efi_string.h>
#include<kernel/core/log.h>
#include<kernel/firmware/efi-domain.h>
#include<kernel/firmware/efi-variable.h>
#include<kernel/tests/selftest.h>

static_assert(EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_AT==0x27,"UEFI authenticated NV variable attribute ABI");
static_assert(EFI_VARIABLE_ATTRIBUTE_NV_BS_RT_HR_AT_AW==0x3F,"UEFI combined variable attribute ABI");

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void quota_tests(efi_domain*domain,const efi_guid*vendor){
	uint8_t*data=malloc(EFI_VARIABLE_DATA_MAX);
	char16 name[]=L"Quota00";
	uint64_t maximum=0,remaining=0,variable_max=0,before=0;
	unsigned count=0;
	check(data!=NULL,"allocate a full-size variable fixture");
	if(!data)return;
	memset(data,0xA5,EFI_VARIABLE_DATA_MAX);
	for(unsigned i=0;i<32;i++){
		name[5]=L'0'+i/10;
		name[6]=L'0'+i%10;
		if(efi_variable_set(domain,name,vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,EFI_VARIABLE_DATA_MAX,data)!=EFI_SUCCESS)break;
		count++;
	}
	check(count>0&&count<16,"the storage quota rejects large variables before unbounded heap use");
	check(!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&before,&variable_max),"read the exhausted quota");
	check(
		efi_variable_set(domain,L"Excess",vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,EFI_VARIABLE_DATA_MAX,data)==EFI_OUT_OF_RESOURCES,
		"an exhausted store reports out of resources"
	);
	check(
		!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)&&remaining==before,
		"a rejected allocation does not consume storage quota"
	);
	for(unsigned i=0;i<count;i++){
		name[5]=L'0'+i/10;
		name[6]=L'0'+i%10;
		if(efi_variable_set(domain,name,vendor,0,0,NULL)!=EFI_SUCCESS){
			check(false,"remove a quota fixture");
			break;
		}
	}
	check(
		!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)&&remaining==maximum,
		"quota fixture cleanup releases every variable"
	);
	free(data);
}

static int efi_variable_selftest(void){
	static const char16 first_name[]=L"TestVariable";
	static const char16 second_name[]=L"SecondVariable";
	static const efi_guid vendor={0x83f7d7c0,0x7d0a,0x4f1c,{0x8e,0x24,0x51,0x42,0x3c,0x4d,0xb1,0x01}};
	static const uint8_t first_data[]={0x10,0x20,0x30};
	static const uint8_t append_data[]={0x40,0x50};
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_domain*foreign=efi_domain_create(6,EFI_EXECUTION_EL0);
	uintn_t size;
	uint32_t attributes=0;
	uint64_t maximum=0,remaining=0,variable_max=0;
	uint8_t readback[sizeof(first_data)+sizeof(append_data)]={0};
	char16 next_name[32]={0};
	efi_guid next_guid={0};
	passed=failed=0;
	check(domain&&foreign,"create independent variable stores");
	if(!domain||!foreign)goto done;
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(first_data),first_data)==EFI_SUCCESS,
		"create a volatile EFI variable"
	);
	size=0;
	check(
		efi_variable_get(domain,first_name,&vendor,&attributes,&size,NULL)==EFI_BUFFER_TOO_SMALL&&
		size==sizeof(first_data)&&attributes==EFI_VARIABLE_BOOTSERVICE_ACCESS,
		"GetVariable reports size and attributes before copying"
	);
	size=sizeof(readback);
	check(
		!efi_variable_get(domain,first_name,&vendor,&attributes,&size,readback)&&
		size==sizeof(first_data)&&!memcmp(readback,first_data,sizeof(first_data)),
		"GetVariable returns data from the owning Runtime"
	);
	size=sizeof(readback);
	check(
		efi_variable_get(foreign,first_name,&vendor,NULL,&size,readback)==EFI_NOT_FOUND,
		"a foreign Runtime cannot read another Runtime's variables"
	);
	check(
		efi_variable_set(
			domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_APPEND_WRITE,sizeof(append_data),append_data
		)==EFI_SUCCESS,
		"APPEND_WRITE extends an existing variable transactionally"
	);
	size=sizeof(readback);
	check(
		!efi_variable_get(domain,first_name,&vendor,NULL,&size,readback)&&size==sizeof(readback)&&
		!memcmp(readback,first_data,sizeof(first_data))&&!memcmp(readback+sizeof(first_data),append_data,sizeof(append_data)),
		"appended variable data remains ordered and bounded"
	);
	check(
		efi_variable_set(domain,second_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(first_data),first_data)==EFI_SUCCESS,
		"create a second variable for enumeration"
	);
	size=sizeof(next_name);
	check(
		!efi_variable_next(domain,&size,next_name,&next_guid)&&!ustrcmp(next_name,first_name)&&
		!memcmp(&next_guid,&vendor,sizeof(vendor)),
		"GetNextVariableName returns the first variable"
	);
	size=sizeof(next_name);
	check(
		!efi_variable_next(domain,&size,next_name,&next_guid)&&!ustrcmp(next_name,second_name),
		"GetNextVariableName advances from the previous name and GUID"
	);
	size=sizeof(next_name);
	check(efi_variable_next(domain,&size,next_name,&next_guid)==EFI_NOT_FOUND,"enumeration ends after the last variable");
	memcpy(next_name,L"Unknown",sizeof(L"Unknown"));
	size=sizeof(next_name);
	check(
		efi_variable_next(domain,&size,next_name,&next_guid)==EFI_INVALID_PARAMETER,
		"enumeration rejects a name and GUID that do not identify a variable"
	);
	next_name[0]=0;
	size=sizeof(char16);
	check(
		efi_variable_next(domain,&size,next_name,&next_guid)==EFI_BUFFER_TOO_SMALL&&size==sizeof(first_name)&&!next_name[0],
		"a short enumeration buffer reports the needed size without changing its cursor"
	);
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_APPEND_WRITE,0,NULL)==EFI_SUCCESS,
		"an empty append preserves an existing variable"
	);
	check(
		efi_variable_set(domain,L"Absent",&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_APPEND_WRITE,0,NULL)==EFI_SUCCESS,
		"an empty append to a missing variable succeeds without creating it"
	);
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_RUNTIME_ACCESS,sizeof(first_data),first_data)==EFI_INVALID_PARAMETER,
		"runtime access requires boot service access"
	);
	check(
		efi_variable_set(
			domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,sizeof(first_data),first_data
		)==EFI_INVALID_PARAMETER,
		"replacement cannot change an existing variable's access attributes"
	);
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,EFI_VARIABLE_DATA_MAX+1,first_data)
			==EFI_INVALID_PARAMETER,
		"oversized data is rejected before accessing its buffer"
	);
	check(
		efi_variable_set(
			domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_NON_VOLATILE,sizeof(first_data),first_data
		)==EFI_UNSUPPORTED,
		"volatile storage cannot claim nonvolatile persistence"
	);
	check(
		!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)&&
		maximum==EFI_VARIABLE_STORAGE_MAX&&remaining<maximum&&variable_max==EFI_VARIABLE_DATA_MAX,
		"QueryVariableInfo reports the quota actually enforced by the store"
	);
	check(
		efi_variable_query(domain,0,&maximum,&remaining,&variable_max)==EFI_INVALID_PARAMETER,
		"QueryVariableInfo requires access attributes"
	);
	check(
		efi_variable_set(domain,first_name,&vendor,0,0,NULL)==EFI_SUCCESS,
		"zero-sized SetVariable deletes a variable without access attributes"
	);
	size=sizeof(readback);
	check(
		efi_variable_get(domain,first_name,&vendor,NULL,&size,readback)==EFI_NOT_FOUND,
		"deleted variables are no longer visible"
	);
	check(
		efi_variable_set(domain,second_name,&vendor,0,sizeof(first_data),first_data)==EFI_SUCCESS,
		"zero Attributes deletes a variable even with nonempty data"
	);
	check(
		!efi_variable_query(domain,EFI_VARIABLE_BOOTSERVICE_ACCESS,&maximum,&remaining,&variable_max)&&remaining==maximum,
		"deleting all variables restores the entire storage quota"
	);
	quota_tests(domain,&vendor);
	check(efi_domain_destroy(domain)==0,"destroy the variable-owning Runtime");
	check(
		efi_variable_set(domain,first_name,&vendor,EFI_VARIABLE_BOOTSERVICE_ACCESS,sizeof(first_data),first_data)==EFI_ABORTED,
		"a destroyed Runtime rejects variable writes even when its last reference remains"
	);
done:
	if(domain){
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

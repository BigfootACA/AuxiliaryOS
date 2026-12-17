/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-handoff-results"
#include"handoff-results.h"
#include"../retained/retained-private.h"
#include<kernel/core/log.h>
#include<kernel/firmware/efi-variable.h>
#include<string.h>

const efi_guid efi_handoff_results_guid={0xe0ca458e,0xdbce,0x44c8,{0x89,0x93,0xf4,0xe6,0x1d,0x3a,0x00,0x1a}};
const char16 efi_handoff_results_name[]=L"AuxHandoffResults";

static void put32(uint8_t*at,uint32_t value){
	for(unsigned i=0;i<4;i++)at[i]=(uint8_t)(value>>(8U*i));
}

size_t efi_handoff_results_encode(uint8_t*out,size_t size){
	device_handoff_result results[DEVICE_HANDOFF_RESULT_MAX];
	size_t count,dropped;
	if(!out||size<EFI_HANDOFF_RESULTS_SIZE)return 0;
	count=device_handoff_results(results,ARRAY_SIZE(results));
	dropped=device_handoff_results_dropped();
	memset(out,0,EFI_HANDOFF_RESULTS_SIZE);
	put32(out,EFI_HANDOFF_RESULTS_MAGIC);
	out[4]=2,out[6]=(uint8_t)count,out[7]=(uint8_t)MIN(dropped,UINT8_MAX);
	for(size_t i=0;i<count;i++){
		uint8_t*entry=out+8U+i*EFI_HANDOFF_RESULTS_ENTRY;
		memcpy(entry,results[i].name,DEVICE_HANDOFF_RESULT_NAME);
		entry[24]=results[i].attempted;
		entry[25]=results[i].truncated;
		put32(entry+28,(uint32_t)results[i].rc);
	}
	return count;
}

efi_status efi_handoff_results_reserve(efi_domain*domain){
	uint8_t data[EFI_HANDOFF_RESULTS_SIZE];
	device_handoff_results_clear();
	efi_handoff_results_encode(data,sizeof(data));
	return efi_variable_set(domain,efi_handoff_results_name,&efi_handoff_results_guid,
		EFI_VARIABLE_ATTRIBUTE_BS_RT,sizeof(data),data);
}

efi_status efi_handoff_results_publish(struct efi_retained_runtime*runtime){
	uint8_t data[EFI_HANDOFF_RESULTS_SIZE];
	size_t count=efi_handoff_results_encode(data,sizeof(data));
	efi_status status=efi_retained_rewrite_variable(runtime,&efi_handoff_results_guid,efi_handoff_results_name,data,sizeof(data));
	log_info("handoff results: %zu entries for the next OS (AuxHandoffResults): %#llx",count,(unsigned long long)status);
	return status;
}

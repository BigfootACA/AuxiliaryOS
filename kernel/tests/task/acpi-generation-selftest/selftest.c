/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-generation-test"
#include"test-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

void acpi_generation_check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

int acpi_test_read_regions(void*context,uint64_t address,void*buffer,size_t size){
	acpi_region*regions=context;
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++){
		if(address<regions[i].physical||address-regions[i].physical>regions[i].size)continue;
		if(size>regions[i].size-(address-regions[i].physical))continue;
		memcpy(buffer,(uint8_t*)regions[i].data+(address-regions[i].physical),size);
		return 0;
	}
	return EFAULT;
}

void acpi_test_export_aml(const void*data,size_t size){
	const uint8_t*bytes=data;
	const char hex[]="0123456789abcdef";
	char text[129];
	log_debug("AML export begin: %zu",size);
	for(size_t at=0;at<size;at+=64){
		size_t count=MIN(size-at,64);
		for(size_t i=0;i<count;i++){
			text[i*2]=hex[bytes[at+i]>>4];
			text[i*2+1]=hex[bytes[at+i]&15];
		}
		text[count*2]=0;
		log_debug("AML export data: %s",text);
	}
	log_debug("AML export end: %08x",crc32(data,size));
}

static int acpi_generation_selftest(void){
	passed=failed=0;
	acpi_set_tests();
	acpi_aml_tests();
	acpi_resource_tests();
	acpi_description_tests();
	acpi_transaction_tests();
	acpi_observation_tests();
	log_info("ACPI generation self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(acpi_generation,"acpi-generation","ACPI generation and observation self test",acpi_generation_selftest,SELFTEST_DEFAULT);

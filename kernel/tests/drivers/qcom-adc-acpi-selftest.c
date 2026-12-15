// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-adc-acpi-test"
#include<errno.h>
#include<stdint.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/sensors/adc/qcom-spmi-adc/adc-acpi.h"

static unsigned int passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
}

static int add_channel(void*tree,const char*name,uint32_t reg,bool gen4){
	int node=fdt_add_subnode(tree,0,name);
	if(node<0)return node;
	if(fdt_setprop_u32(tree,node,"reg",reg))return -1;
	if(fdt_setprop_string(tree,node,"label",name))return -1;
	if(fdt_setprop(tree,node,"qcom,ratiometric",NULL,0))return -1;
	if(gen4&&fdt_setprop(tree,node,"qcom,adc5-gen4",NULL,0))return -1;
	return 0;
}

static bool package_shape(const aml_bytes*bytes,unsigned int*elements,bool*ends_full_scale){
	size_t offset=1;
	unsigned int length_bytes;
	if(bytes->size<4||bytes->data[0]!=0x12)return false;
	length_bytes=bytes->data[1]>>6;
	offset+=1+length_bytes;
	if(offset>=bytes->size)return false;
	*elements=bytes->data[offset];
	*ends_full_scale=bytes->size>=3&&
		bytes->data[bytes->size-3]==0x0B&&
		bytes->data[bytes->size-2]==0xFF&&
		bytes->data[bytes->size-1]==0xFF;
	return true;
}

static void test_channel(void*tree,const char*name,unsigned int want_elements,bool want_full_scale,const char*message){
	aml_bytes bytes;
	unsigned int elements=0;
	bool full_scale=false;
	int node=fdt_path_offset(tree,name);
	aml_bytes_init(&bytes);
	check(node>=0&&qcom_adc_acpi_gen_channel(&bytes,tree,node),message);
	check(package_shape(&bytes,&elements,&full_scale),message);
	check(elements==want_elements,message);
	check(full_scale==want_full_scale,message);
	aml_bytes_free(&bytes);
}

static int qcom_adc_acpi_selftest(void){
	uint8_t tree[1024] __attribute__((aligned(8)));
	passed=failed=0;
	if(fdt_create_empty_tree(tree,sizeof(tree))||
	   add_channel(tree,"gen4_therm",0x74b,true)||
	   add_channel(tree,"gen3_therm",0x46,false)){
		log_error("cannot build the device tree");
		return EIO;
	}
	test_channel(tree,"/gen4_therm",13,true,"a gen4 thermistor carries its 16-bit ratiometric full scale");
	test_channel(tree,"/gen3_therm",12,false,"a gen3 thermistor keeps the shared full scale");
	log_info("Qualcomm ADC ACPI self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_adc_acpi,"qcom-adc-acpi",
	"Qualcomm ADC channel packages for Windows",qcom_adc_acpi_selftest,
	SELFTEST_DEFAULT);

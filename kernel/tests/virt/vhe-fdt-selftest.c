/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virt-vhe-fdt-test"
#include<arch/arm64/hyp.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>

#define FDT_BUFFER_SIZE 512U
#define FDT_MEM_RSV_OFF 40U
#define FDT_STRUCT_OFF 56U
#define FDT_MAGIC 0xd00dfeedU
#define FDT_BEGIN_NODE 1U
#define FDT_END_NODE 2U
#define FDT_PROP 3U
#define FDT_END 9U

typedef struct fdt_fixture{
	uint8_t data[FDT_BUFFER_SIZE] __attribute__((aligned(8)));
	uint32_t total;
	uint32_t strings_off;
	uint32_t strings_size;
	uint32_t chosen_tag;
	uint32_t chosen_name;
	uint32_t prop_len_off;
	uint32_t prop_nameoff_off;
	uint32_t prop_data;
	uint32_t prop_size;
	uint32_t end;
}fdt_fixture;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint32_t align4(uint32_t value){
	return (value+3)&~3U;
}

static void put_be32(uint8_t*data,uint32_t offset,uint32_t value){
	data[offset]=value>>24;
	data[offset+1]=value>>16;
	data[offset+2]=value>>8;
	data[offset+3]=value;
}

static void fixture_build(fdt_fixture*f,const char*args){
	uint32_t at=FDT_STRUCT_OFF,size=(uint32_t)strlen(args)+1;

	memzero(f,sizeof(*f));
	put_be32(f->data,at,FDT_BEGIN_NODE);
	at+=8; /* Empty root name plus its padding. */
	f->chosen_tag=at;
	put_be32(f->data,at,FDT_BEGIN_NODE);
	at+=4;
	f->chosen_name=at;
	memcpy(f->data+at,"chosen",7);
	at+=8;
	put_be32(f->data,at,FDT_PROP);
	f->prop_len_off=at+4;
	f->prop_nameoff_off=at+8;
	f->prop_data=at+12;
	put_be32(f->data,f->prop_len_off,size);
	put_be32(f->data,f->prop_nameoff_off,0);
	memcpy(f->data+f->prop_data,args,size);
	f->prop_size=size;
	at+=12+align4(size);
	put_be32(f->data,at,FDT_END_NODE);
	at+=4;
	put_be32(f->data,at,FDT_END_NODE);
	at+=4;
	f->end=at;
	put_be32(f->data,at,FDT_END);
	at+=4;
	uint32_t struct_size=at-FDT_STRUCT_OFF;
	f->strings_off=at;
	memcpy(f->data+at,"bootargs",9);
	f->strings_size=9;
	at+=9;
	f->total=align4(at);
	put_be32(f->data,0,FDT_MAGIC);
	put_be32(f->data,4,f->total);
	put_be32(f->data,8,FDT_STRUCT_OFF);
	put_be32(f->data,12,f->strings_off);
	put_be32(f->data,16,FDT_MEM_RSV_OFF);
	put_be32(f->data,20,17);
	put_be32(f->data,24,16);
	put_be32(f->data,32,f->strings_size);
	put_be32(f->data,36,struct_size);
}

static void expect_fdt(const fdt_fixture*f,uint64_t trusted_size,bool expected,const char*description){
	bool first=arm64_vhe_fdt_disabled(f->data,trusted_size);
	bool second=arm64_vhe_fdt_disabled(f->data,trusted_size);
	check(first==expected&&second==expected,description);
}

static void expect_fdt_pointer(const uint8_t*data,uint64_t trusted_size,bool expected,const char*description){
	bool first=arm64_vhe_fdt_disabled(data,trusted_size);
	bool second=arm64_vhe_fdt_disabled(data,trusted_size);
	check(first==expected&&second==expected,description);
}

static void fdt_cases(void){
	fdt_fixture base,test;
	fixture_build(&base,"console=ttyAMA0");
	expect_fdt(&base,base.total,false,"accept a valid bounded FDT without the nVHE token");
	expect_fdt(&base,0,true,"reject early VHE when no trusted FDT size is available");
	expect_fdt(&base,base.total-1,true,"reject a total size beyond the trusted handoff");
	expect_fdt_pointer(base.data+1,sizeof(base.data)-1,true,"reject a misaligned FDT pointer before reading it");
	expect_fdt_pointer((const void*)(UINTPTR_MAX-15),64,true,"reject a base and trusted size that overflow the address space");
	expect_fdt_pointer(base.data,32,true,"reject a trusted region shorter than the fixed header");

	fixture_build(&test,"loglevel=6 virt_test_engine=nvhe kernel_only_test");
	expect_fdt(&test,test.total,true,"disable early VHE for the exact nVHE boot argument");
	fixture_build(&test,"x=virt_test_engine=nvhe");
	expect_fdt(&test,test.total,false,"ignore the nVHE token without a leading argument boundary");
	fixture_build(&test,"virt_test_engine=nvhex");
	expect_fdt(&test,test.total,false,"ignore an nVHE token prefix with a trailing character");

	test=base;
	put_be32(test.data,0,0);
	expect_fdt(&test,test.total,true,"reject a bad FDT magic");
	test=base;
	put_be32(test.data,4,35);
	expect_fdt(&test,test.total,true,"reject a truncated FDT header");
	test=base;
	put_be32(test.data,20,15);
	expect_fdt(&test,test.total,true,"reject an unsupported FDT version");
	test=base;
	put_be32(test.data,24,18);
	expect_fdt(&test,test.total,true,"reject an unsupported compatible version");

	test=base;
	put_be32(test.data,12,test.chosen_tag);
	expect_fdt(&test,test.total,true,"reject overlapping structure and string blocks");
	test=base;
	put_be32(test.data,36,UINT32_MAX);
	expect_fdt(&test,test.total,true,"reject an overflowing structure block size");
	test=base;
	put_be32(test.data,12,test.total-8);
	expect_fdt(&test,test.total,true,"reject a string block that overruns the trusted handoff");

	test=base;
	test.data[test.chosen_name+6]='x';
	test.data[test.chosen_name+7]='x';
	put_be32(test.data,36,test.chosen_name+8-FDT_STRUCT_OFF);
	expect_fdt(&test,test.total,true,"reject a node name without a terminating NUL");
	test=base;
	put_be32(test.data,test.chosen_tag,0x7fffffff);
	expect_fdt(&test,test.total,true,"reject an unknown structure tag");
	test=base;
	put_be32(test.data,test.end,FDT_END_NODE);
	expect_fdt(&test,test.total,true,"reject an unmatched END_NODE");
	test=base;
	put_be32(test.data,36,test.end-FDT_STRUCT_OFF-4);
	expect_fdt(&test,test.total,true,"reject a structure block without END");

	test=base;
	put_be32(test.data,test.prop_len_off,UINT32_MAX);
	expect_fdt(&test,test.total,true,"reject an oversized property");
	test=base;
	put_be32(test.data,test.prop_nameoff_off,test.strings_size);
	expect_fdt(&test,test.total,true,"reject a property name beyond the strings");
	test=base;
	put_be32(test.data,test.prop_nameoff_off,UINT32_MAX);
	expect_fdt(&test,test.total,true,"reject an overflowing property name offset");
	test=base;
	test.data[test.prop_data+test.prop_size-1]='x';
	expect_fdt(&test,test.total,true,"reject a bootargs property without a terminating NUL");
}

static int run_test(void){
	passed=failed=0;
	fdt_cases();
	log_info("VHE FDT bounds self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_vhe_fdt,"virt-vhe-fdt","early VHE FDT bounds",run_test,0);

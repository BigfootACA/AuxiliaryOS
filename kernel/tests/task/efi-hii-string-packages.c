/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-hii-string-packages-test"
#include"../../uefi/providers/hii/string-private.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

typedef struct string_package_fixture{
	efi_hii_package_list_header list;
	efi_hii_string_package_hdr strings;
	char language[6];
	uint8_t blocks[12];
	uint32_t end;
}__attribute__((packed)) string_package_fixture;

static string_package_fixture fixture(void){
	string_package_fixture value={
		.list={.guid={0x728ae7c6,0xf97f,0x4844,{0x94,0x55,0x7e,0xfa,0x57,0x84,0xc2,0xa8}},.length=sizeof(value)},
		.strings={
			.header={.length=sizeof(value.strings)+sizeof(value.language)+sizeof(value.blocks),.type=EFI_HII_PACKAGE_STRINGS},
			.hdr_size=sizeof(value.strings)+sizeof(value.language),
			.string_info_offset=sizeof(value.strings)+sizeof(value.language),
		},
		.language="en-US",
		.blocks={EFI_HII_SIBT_STRING_UCS2,'A',0,0,0,EFI_HII_SIBT_SKIP2,0,0,EFI_HII_SIBT_DUPLICATE,1,0,EFI_HII_SIBT_END},
		.end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(uint32_t),
	};
	return value;
}

static bool rejects(const string_package_fixture*value){
	efi_hii_strings strings={0};
	efi_status status=efi_hii_strings_parse((const void*)value,sizeof(*value),&strings);
	efi_hii_strings_free(&strings);
	return status==EFI_INVALID_PARAMETER;
}

static void malformed(void){
	string_package_fixture value=fixture();
	efi_hii_strings strings={0};
	efi_status status=efi_hii_strings_parse((void*)&value,sizeof(value),&strings);
	check(status==EFI_SUCCESS&&strings.maximum==2,"bounded decoder imports a zero-count skip and valid backward duplicate");
	if(status==EFI_SUCCESS){
		container_val(package,list_first(strings.packages),efi_hii_string_package,node);
		check(efi_hii_string_resolve(package,2)==efi_hii_string_resolve(package,1),"duplicates share their original logical string");
	}
	efi_hii_strings_free(&strings);
	value.strings.hdr_size=UINT32_MAX;
	check(rejects(&value),"string package header cannot escape the package extent");
	value=fixture();
	value.strings.string_info_offset=sizeof(value.strings)-1;
	check(rejects(&value),"StringInfoOffset cannot point into the fixed header");
	value=fixture();
	memset(value.language,'x',sizeof(value.language));
	check(rejects(&value),"language terminator must lie inside HdrSize");
	value=fixture();
	value.strings.language_name=UINT16_MAX;
	check(rejects(&value),"LanguageName must reference defined string text");
	value=fixture();
	value.blocks[9]=2;
	check(rejects(&value),"a duplicate cannot refer to itself");
	value=fixture();
	value.blocks[9]=3;
	check(rejects(&value),"a duplicate cannot refer forward");
	value=fixture();
	value.blocks[6]=value.blocks[7]=UINT8_MAX;
	check(rejects(&value),"skip counts cannot overflow the UINT16 string ID space");
	value=fixture();
	value.blocks[0]=EFI_HII_SIBT_STRING_UCS2_FONT;
	check(rejects(&value),"nondefault font IDs must be declared before use");
	value=fixture();
	value.blocks[0]=EFI_HII_SIBT_EXT4;
	memset(value.blocks+2,0xff,sizeof(uint32_t));
	check(rejects(&value),"extended block length cannot overlap following packages");
	value=fixture();
	value.blocks[0]=EFI_HII_SIBT_EXT1;
	value.blocks[2]=0;
	check(rejects(&value),"zero-length extended blocks do not create infinite loops");
}

static void limits(void){
	string_package_fixture value=fixture();
	size_t repeated=EFI_HII_STRING_DECODE_LIMIT/sizeof(efi_hii_string_package)+2;
	size_t package_size=sizeof(value)-sizeof(value.list)-sizeof(value.end);
	size_t total=sizeof(value.list)+repeated*package_size+sizeof(value.end);
	uint8_t*bytes=malloc(total);
	if(!check(bytes!=NULL,"prepare many compact packages for decoded metadata quota verification"))return;
	value.list.length=total;
	memcpy(bytes,&value.list,sizeof(value.list));
	for(size_t i=0;i<repeated;i++)memcpy(bytes+sizeof(value.list)+i*package_size,&value.strings,package_size);
	memcpy(bytes+total-sizeof(value.end),&value.end,sizeof(value.end));
	efi_hii_strings strings={0};
	efi_status status=efi_hii_strings_parse(bytes,total,&strings);
	check(
		status==EFI_OUT_OF_RESOURCES&&strings.decoded_bytes<=EFI_HII_STRING_DECODE_LIMIT,
		"metadata expansion is charged before allocation and capped independently of raw package size"
	);
	efi_hii_strings_free(&strings);
	free(bytes);
}

static void isolation(void){
	efi_domain*a=efi_domain_create(9,EFI_EXECUTION_EL0),*b=efi_domain_create(9,EFI_EXECUTION_EL0);
	uintn_t memory=0,foreign=0;
	if(!check(a&&b,"create two unrelated HII String address spaces"))goto done;
	if(!check(!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"create independent String protocol tables"))goto done;
	if(!check(
		!efi_domain_allocate_owned(a,efi_bs_data,1,VM_READ|VM_WRITE,&memory)&&
		!efi_domain_allocate_owned(b,efi_bs_data,1,VM_READ|VM_WRITE,&foreign),"allocate independent method argument pages"
	))goto done;
	string_package_fixture value=fixture();
	efi_hii_database*state_a=efi_provider_state(a,EFI_PROVIDER_HII_DATABASE),*state_b=efi_provider_state(b,EFI_PROVIDER_HII_DATABASE);
	uintn_t token=efi_hii_handle_new();
	efi_hii_list record={.handle=token,.bytes=(void*)&value,.size=sizeof(value),.live=true};
	list_obj_add(&state_a->lists,&record.node);
	memcpy((void*)mm_phys_to_virt(memory),"en-US",6);
	size_t size=32;
	memcpy((void*)mm_phys_to_virt(memory+64),&size,sizeof(size));
	uint64_t args[]={state_a->string_interface,memory,token,1,memory+128,memory+64,0};
	check(efi_hii_string_method(NULL,state_a,EFI_HII_GET_STRING,args)==EFI_SUCCESS,"this Runtime can read its own registered package");
	args[0]=state_b->string_interface;
	args[1]=foreign;
	check(efi_hii_string_method(NULL,state_b,EFI_HII_GET_STRING,args)==EFI_NOT_FOUND,"a HII handle from another Runtime is not a local package");
	args[0]=state_a->string_interface;
	args[1]=memory;
	args[4]=foreign;
	check(efi_hii_string_method(NULL,state_a,EFI_HII_GET_STRING,args)==EFI_INVALID_PARAMETER,"String output cannot use another Runtime's physical pages");
	args[1]=foreign;
	args[4]=memory+128;
	check(efi_hii_string_method(NULL,state_a,EFI_HII_GET_STRING,args)==EFI_INVALID_PARAMETER,"foreign language pointers cannot be imported as scalar tags");
	list_obj_strip(&state_a->lists,&record.node);
done:
	if(a){
		(void)efi_domain_terminate(a);
		efi_domain_unref(a);
	}
	if(b){
		(void)efi_domain_terminate(b);
		efi_domain_unref(b);
	}
}

static int packages_selftest(void){
	passed=failed=0;
	malformed();
	limits();
	isolation();
	log_info("EFI HII string package self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_hii_string_packages,"efi-hii-string-packages","HII string malformed packages, quotas and isolation",packages_selftest,0);

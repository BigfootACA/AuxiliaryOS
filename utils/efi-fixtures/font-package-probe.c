/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_string.h>
#include<efi/protocols/hii_package_list.h>

static efi_system_table*system_table;

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*output=destination;
	const uint8_t*input=source;
	for(size_t i=0;i<size;i++)output[i]=input[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*output=destination;
	for(size_t i=0;i<size;i++)output[i]=(uint8_t)value;
	return destination;
}

static efi_status failure(unsigned line){
	char16 number[16]={0};
	unsigned at=14;
	do{
		number[at--]='0'+line%10;
		line/=10;
	}while(line);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"EFI font package failure line ");
	(void)system_table->con_stdout->output_string(system_table->con_stdout,number+at+1);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"\r\n");
	return EFI_ABORTED;
}

#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	system_table=system;
	efi_boot_services*boot=system->boot_services;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID,strings_guid=EFI_HII_STRING_PROTOCOL_GUID;
	efi_hii_database_protocol*database=NULL;
	efi_hii_string_protocol*strings=NULL;
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS&&database);
	REQUIRE(boot->locate_proto(&strings_guid,NULL,(void**)&strings)==EFI_SUCCESS&&strings);
	struct{
		efi_hii_package_list_header list;
		efi_hii_font_package_hdr font;
		char16 family[8];
		uint8_t blocks[9];
		uint32_t end;
	}__attribute__((packed)) bytes={
		.list={.guid={0x1f84bdea,0x961e,0x438d,{0xa2,0x62,0xe3,0x14,0x49,0xda,0x7e,0x15}},.length=sizeof(bytes)},
		.font={
			.header={.length=sizeof(bytes.font)+sizeof(bytes.family)+sizeof(bytes.blocks),.type=EFI_HII_PACKAGE_FONTS},
			.hdr_size=sizeof(bytes.font)+sizeof(bytes.family),
			.glyph_block_offset=sizeof(bytes.font)+sizeof(bytes.family),
			.cell={8,1,0,0,8},
		},
		.family=L"Fixture",
		.blocks={EFI_HII_GIBT_SKIP1,64,EFI_HII_GIBT_GLYPH_DEFAULT,0x80,EFI_HII_GIBT_DUPLICATE,'A',0,EFI_HII_GIBT_EXT1,0},
		.end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(uint32_t),
	};
	/* Invalid extended block first: failure must leave Handle unchanged. */
	efi_hii_handle handle=(void*)1;
	REQUIRE(database->new_package_list(database,&bytes.list,image,&handle)==EFI_INVALID_PARAMETER&&handle==(void*)1);
	bytes.blocks[7]=EFI_HII_GIBT_SKIP1;
	bytes.blocks[8]=0;
	REQUIRE(database->new_package_list(database,&bytes.list,image,&handle)==EFI_INVALID_PARAMETER);
	bytes.blocks[7]=bytes.blocks[8]=EFI_HII_GIBT_END;
	/* Trim the duplicate END byte from the declared payload. */
	uint8_t valid[sizeof(bytes)];
	memcpy(valid,&bytes,sizeof(bytes)-sizeof(bytes.end)-1);
	memcpy(valid+sizeof(bytes)-sizeof(bytes.end)-1,&bytes.end,sizeof(bytes.end));
	uint32_t length=sizeof(bytes)-1;
	memcpy(valid+offsetof(efi_hii_package_list_header,length),&length,sizeof(length));
	uint32_t word=(uint32_t)EFI_HII_PACKAGE_FONTS<<EFI_HII_PACKAGE_TYPE_SHIFT|(bytes.font.header.length-1);
	memcpy(valid+sizeof(bytes.list),&word,sizeof(word));
	REQUIRE(database->new_package_list(database,(void*)valid,image,&handle)==EFI_SUCCESS&&handle);
	struct{efi_hii_font_style style;uint16_t size;char16 name[8];}font={0,1,L"Fixture"};
	efi_string_id id=0;
	REQUIRE(strings->new_string(strings,handle,&id,"en-US",L"English",L"AB",(const void*)&font)==EFI_SUCCESS);
	char16 text[8];
	uintn_t size=sizeof(text);
	efi_font_info*returned=NULL;
	REQUIRE(strings->get_string(strings,"en-US",handle,id,text,&size,&returned)==EFI_SUCCESS&&returned&&returned->size==1);
	REQUIRE(text[0]=='A'&&text[1]=='B'&&boot->free_pool(returned)==EFI_SUCCESS);
	uintn_t export_size=0;
	REQUIRE(database->export_package_lists(database,handle,&export_size,NULL)==EFI_BUFFER_TOO_SMALL);
	void*exported=NULL;
	REQUIRE(boot->alloc_pool(efi_bs_data,export_size,&exported)==EFI_SUCCESS);
	REQUIRE(database->export_package_lists(database,handle,&export_size,exported)==EFI_SUCCESS);
	bytes.blocks[5]='B';
	REQUIRE(database->update_package_list(database,handle,&bytes.list)==EFI_INVALID_PARAMETER);
	size=sizeof(text);
	REQUIRE(strings->get_string(strings,"en-US",handle,id,text,&size,NULL)==EFI_SUCCESS&&text[0]=='A');
	REQUIRE(database->remove_package_list(database,handle)==EFI_SUCCESS);
	REQUIRE(database->new_package_list(database,exported,image,&handle)==EFI_SUCCESS&&database->remove_package_list(database,handle)==EFI_SUCCESS);
	REQUIRE(boot->free_pool(exported)==EFI_SUCCESS);
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI font package native probe passed\r\n");
	return EFI_SUCCESS;
}

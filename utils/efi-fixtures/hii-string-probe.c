/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_string.h>
#include<efi/protocols/hii_package_list.h>

typedef enum string_probe_id{
	STRING_LANGUAGE_NAME=1,
	STRING_FIRST,
	STRING_SECOND,
	STRING_DUPLICATE,
	STRING_SKIPPED,
	STRING_COMPRESSED,
	STRING_FONT,
	STRING_CONTROL,
}string_probe_id;

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_hii_database_protocol*database;
static efi_hii_string_protocol*strings;
static efi_hii_handle handle;
static efi_string_id added_id;
static unsigned notified;
static bool notification_failed;
static const efi_guid list_guid={0x7fd80915,0x1b12,0x45ae,{0x89,0x0c,0xdf,0x7c,0x23,0xb8,0x78,0xe3}};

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

static size_t ascii_size(const char*string){
	size_t size=1;
	while(*string++)size++;
	return size;
}

static size_t text_size(const char16*string){
	size_t count=1;
	while(*string++)count++;
	return count*sizeof(char16);
}

static bool equal(const void*a,const void*b,size_t size){
	const uint8_t*x=a,*y=b;
	for(size_t i=0;i<size;i++)if(x[i]!=y[i])return false;
	return true;
}

static void append(uint8_t*bytes,size_t*at,const void*data,size_t size){
	memcpy(bytes+*at,data,size);
	*at+=size;
}

static void append_text(uint8_t*bytes,size_t*at,const char16*text){
	uint8_t type=EFI_HII_SIBT_STRING_UCS2;
	append(bytes,at,&type,sizeof(type));
	append(bytes,at,text,text_size(text));
}

static void string_package(uint8_t*bytes,size_t*at,const char*language,bool chinese){
	static const char16 windows[]={0,0x80,0x100,0x300,0x2000,0x2080,0x2100,0x3000,0x80,0xc0,0x400,0x600,0x900,0x3040,0x30a0,0xff00};
	size_t start=*at;
	efi_hii_string_package_hdr header={
		.header={.length=0,.type=EFI_HII_PACKAGE_STRINGS},
		.hdr_size=sizeof(header)+ascii_size(language),
		.string_info_offset=sizeof(header)+ascii_size(language),
		.language_name=STRING_LANGUAGE_NAME,
	};
	memcpy(header.language_window,windows,sizeof(windows));
	append(bytes,at,&header,sizeof(header));
	append(bytes,at,language,ascii_size(language));
	append_text(bytes,at,chinese?L"Chinese":L"English");
	const uint8_t multiple[]={EFI_HII_SIBT_STRINGS_UCS2,2,0};
	append(bytes,at,multiple,sizeof(multiple));
	append(bytes,at,chinese?L"\u4f60\u597d":L"alpha",text_size(chinese?L"\u4f60\u597d":L"alpha"));
	append(bytes,at,L"beta",text_size(L"beta"));
	const uint8_t alias[]={EFI_HII_SIBT_DUPLICATE,STRING_FIRST,0,EFI_HII_SIBT_SKIP1,1};
	append(bytes,at,alias,sizeof(alias));
	const uint8_t compressed[]={EFI_HII_SIBT_STRING_SCSU,0x12,0xa1,0xb3,0};
	append(bytes,at,compressed,sizeof(compressed));
	efi_hii_sibt_font_block font={
		.header={{EFI_HII_SIBT_EXT2},EFI_HII_SIBT_FONT,sizeof(font)+text_size(L"Fixture")},
		.font_id=7,
		.font_size=16,
		.font_style=EFI_HII_FONT_STYLE_BOLD,
	};
	append(bytes,at,&font,sizeof(font));
	append(bytes,at,L"Fixture",text_size(L"Fixture"));
	const uint8_t font_type[]={EFI_HII_SIBT_STRING_UCS2_FONT,7};
	append(bytes,at,font_type,sizeof(font_type));
	append(bytes,at,L"fonted",text_size(L"fonted"));
	const uint8_t controls[]={EFI_HII_SIBT_STRING_SCSU,0x7f,0,7,0x7f,1,16,0x7f,0x20,'A',0x7f,0x21,0x01,0x7f,0};
	append(bytes,at,controls,sizeof(controls));
	const uint8_t extension[]={EFI_HII_SIBT_EXT1,0x7e,4,0xa5,EFI_HII_SIBT_END};
	append(bytes,at,extension,sizeof(extension));
	header.header.length=*at-start;
	memcpy(bytes+start,&header,sizeof(header));
}

static size_t build_list(uint8_t*bytes){
	efi_hii_package_list_header header={.guid=list_guid};
	size_t at=0;
	append(bytes,&at,&header,sizeof(header));
	string_package(bytes,&at,"en-US;en-GB",false);
	string_package(bytes,&at,"zh-Hans",true);
	efi_hii_font_package_hdr font={
		.header={.length=sizeof(font)+text_size(L"Fixture")+1,.type=EFI_HII_PACKAGE_FONTS},
		.hdr_size=sizeof(font)+text_size(L"Fixture"),
		.glyph_block_offset=sizeof(font)+text_size(L"Fixture"),
		.cell={.width=8,.height=16,.advance_x=8},
		.font_style=EFI_HII_FONT_STYLE_BOLD,
	};
	append(bytes,&at,&font,sizeof(font));
	append(bytes,&at,L"Fixture",text_size(L"Fixture"));
	uint8_t font_end=EFI_HII_GIBT_END;
	append(bytes,&at,&font_end,sizeof(font_end));
	uint32_t end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|(uint32_t)sizeof(end);
	append(bytes,&at,&end,sizeof(end));
	header.length=at;
	memcpy(bytes,&header,sizeof(header));
	return at;
}

static efi_status failure(unsigned line){
	char16 number[16]={0};
	unsigned at=14;
	do{
		number[at--]='0'+line%10;
		line/=10;
	}while(line);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"EFI HII string failure line ");
	(void)system_table->con_stdout->output_string(system_table->con_stdout,number+at+1);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"\r\n");
	return EFI_ABORTED;
}

#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

static bool text_is(const char*language,efi_string_id id,const char16*expected){
	uintn_t size=0;
	if(strings->get_string(strings,language,handle,id,NULL,&size,NULL)!=EFI_BUFFER_TOO_SMALL||size!=text_size(expected))return false;
	char16 buffer[128];
	size=sizeof(buffer);
	efi_status status=strings->get_string(strings,language,handle,id,buffer,&size,NULL);
	return status==EFI_SUCCESS&&size==text_size(expected)&&equal(buffer,expected,size);
}

static efi_status efiapi new_language_notify(
	uint8_t type,const efi_guid*guid,const efi_hii_package_header*package,efi_hii_handle record,efi_hii_database_notify_type action
){
	notified++;
	if(type!=EFI_HII_PACKAGE_STRINGS||guid||!package||record!=handle||action!=EFI_HII_DATABASE_NOTIFY_NEW_PACK)notification_failed=true;
	if(!text_is("de-DE",added_id,L"German text"))notification_failed=true;
	if(strings->set_string(strings,record,added_id,"de-DE",L"changed during notification",NULL)!=EFI_SUCCESS)notification_failed=true;
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID,string_guid=EFI_HII_STRING_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS&&database);
	REQUIRE(boot->locate_proto(&string_guid,NULL,(void**)&strings)==EFI_SUCCESS&&strings);
	uint8_t list[2048];
	size_t length=build_list(list);
	REQUIRE(database->new_package_list(database,(void*)list,image,&handle)==EFI_SUCCESS&&handle);
	uintn_t size=0;
	REQUIRE(strings->get_languages(strings,handle,NULL,&size)==EFI_BUFFER_TOO_SMALL&&size==ascii_size("en-US;en-GB;zh-Hans"));
	char languages[256];
	size=sizeof(languages);
	REQUIRE(strings->get_languages(strings,handle,languages,&size)==EFI_SUCCESS&&equal(languages,"en-US;en-GB;zh-Hans",size));
	size=sizeof(languages);
	REQUIRE(strings->get_secondary_languages(strings,handle,"EN-us",languages,&size)==EFI_SUCCESS&&equal(languages,"en-GB",size));
	size=sizeof(languages);
	REQUIRE(strings->get_secondary_languages(strings,handle,"zh-Hans",languages,&size)==EFI_SUCCESS&&size==1&&!languages[0]);
	REQUIRE(text_is("en-GB",STRING_FIRST,L"alpha")&&text_is("EN-us-x-private",STRING_FIRST,L"alpha"));
	REQUIRE(text_is("zh-Hans",STRING_FIRST,L"\u4f60\u597d")&&text_is("en-US",STRING_COMPRESSED,L"\u0421\u0433"));
	REQUIRE(text_is("en-US",STRING_DUPLICATE,L"alpha"));
	REQUIRE(text_is("en-US",STRING_CONTROL,L"\uf707\uf810\uf620" L"A\uf621\x7f"));
	size=0;
	REQUIRE(strings->get_string(strings,"fr-FR",handle,STRING_FIRST,NULL,&size,NULL)==EFI_INVALID_LANGUAGE);
	REQUIRE(strings->get_string(strings,"en-US",handle,STRING_SKIPPED,NULL,&size,NULL)==EFI_NOT_FOUND);
	REQUIRE(strings->get_string(strings,NULL,handle,STRING_FIRST,NULL,&size,NULL)==EFI_INVALID_PARAMETER);
	REQUIRE(strings->get_string(strings,"en-US",handle,0,NULL,&size,NULL)==EFI_INVALID_PARAMETER);
	static const uintn_t readonly=0;
	REQUIRE(strings->get_string(strings,"en-US",handle,STRING_FIRST,NULL,(void*)&readonly,NULL)==EFI_INVALID_PARAMETER);
	struct{
		efi_string_id id;
		uint8_t guard[6];
	}output={0,{1,2,3,4,5,6}};
	REQUIRE(strings->new_string(strings,handle,&output.id,"en-US",NULL,L"new value",NULL)==EFI_SUCCESS&&output.id>STRING_CONTROL);
	static const uint8_t guard[]={1,2,3,4,5,6};
	REQUIRE(equal(output.guard,guard,sizeof(guard))&&text_is("en-US",output.id,L"new value"));
	size=0;
	REQUIRE(strings->get_string(strings,"zh-Hans",handle,output.id,NULL,&size,NULL)==EFI_INVALID_LANGUAGE);
	REQUIRE(strings->set_string(strings,handle,output.id,"zh-Hans",L"\u8fd0\u884c",NULL)==EFI_SUCCESS&&text_is("zh-Hans",output.id,L"\u8fd0\u884c"));
	REQUIRE(strings->set_string(strings,handle,STRING_DUPLICATE,"en-US",L"alias update",NULL)==EFI_SUCCESS);
	REQUIRE(text_is("en-US",STRING_FIRST,L"alias update")&&text_is("en-US",STRING_DUPLICATE,L"alias update"));
	REQUIRE(strings->set_string(strings,handle,STRING_SKIPPED,"en-US",L"fill skip",NULL)==EFI_SUCCESS&&text_is("en-US",STRING_SKIPPED,L"fill skip"));
	REQUIRE(strings->set_string(strings,handle,STRING_FIRST,"en-US",L"\uf000",NULL)==EFI_INVALID_PARAMETER);
	REQUIRE(text_is("en-US",STRING_FIRST,L"alias update"));
	char16 text[128];
	efi_font_info*returned=NULL;
	size=sizeof(text);
	REQUIRE(strings->get_string(strings,"en-US",handle,STRING_FONT,text,&size,&returned)==EFI_SUCCESS&&returned);
	REQUIRE(returned->style==EFI_HII_FONT_STYLE_BOLD&&returned->size==16&&equal(returned->name,L"Fixture",text_size(L"Fixture")));
	REQUIRE(boot->free_pool(returned)==EFI_SUCCESS);
	struct{
		efi_hii_font_style style;
		uint16_t size;
		char16 name[16];
	}font={EFI_HII_FONT_STYLE_BOLD,16,L"Fixture"};
	efi_string_id font_id=0;
	REQUIRE(strings->new_string(strings,handle,&font_id,"en-US",NULL,L"new font",(void*)&font)==EFI_SUCCESS&&font_id>output.id);
	REQUIRE(strings->set_string(strings,handle,font_id,"en-US",L"keep font",NULL)==EFI_SUCCESS);
	size=sizeof(text);
	REQUIRE(strings->get_string(strings,"en-US",handle,font_id,text,&size,&returned)==EFI_SUCCESS&&returned&&returned->size==16);
	REQUIRE(boot->free_pool(returned)==EFI_SUCCESS);
	font.size=17;
	efi_string_id untouched=UINT16_MAX;
	REQUIRE(strings->new_string(strings,handle,&untouched,"en-US",NULL,L"reject font",(void*)&font)==EFI_INVALID_PARAMETER&&untouched==UINT16_MAX);
	efi_handle registration=NULL;
	efi_status status=database->register_package_notify(
		database,EFI_HII_PACKAGE_STRINGS,NULL,new_language_notify,EFI_HII_DATABASE_NOTIFY_NEW_PACK,&registration
	);
	REQUIRE(status==EFI_SUCCESS);
	REQUIRE(strings->new_string(strings,handle,&added_id,"de-DE",L"Deutsch",L"German text",NULL)==EFI_SUCCESS&&notified==1&&!notification_failed);
	REQUIRE(text_is("de-DE",added_id,L"changed during notification"));
	REQUIRE(database->unregister_package_notify(database,registration)==EFI_SUCCESS);
	size=0;
	REQUIRE(database->export_package_lists(database,handle,&size,NULL)==EFI_BUFFER_TOO_SMALL&&size>length);
	void*exported=NULL;
	REQUIRE(boot->alloc_pool(efi_bs_data,size,&exported)==EFI_SUCCESS);
	REQUIRE(database->export_package_lists(database,handle,&size,exported)==EFI_SUCCESS);
	bool extension_found=false;
	static const uint8_t extension[]={EFI_HII_SIBT_EXT1,0x7e,4,0xa5};
	for(uintn_t i=0;i+sizeof(extension)<=size;i++)if(equal((uint8_t*)exported+i,extension,sizeof(extension)))extension_found=true;
	REQUIRE(extension_found);
	efi_hii_handle stale=handle;
	REQUIRE(database->remove_package_list(database,handle)==EFI_SUCCESS);
	REQUIRE(strings->get_string(strings,"en-US",stale,STRING_FIRST,text,&size,NULL)==EFI_NOT_FOUND);
	REQUIRE(database->new_package_list(database,exported,image,&handle)==EFI_SUCCESS&&handle!=stale);
	REQUIRE(text_is("en-US",STRING_FIRST,L"alias update")&&text_is("de-DE",added_id,L"changed during notification"));
	REQUIRE(text_is("en-US",STRING_CONTROL,L"\uf707\uf810\uf620" L"A\uf621\x7f"));
	REQUIRE(boot->free_pool(exported)==EFI_SUCCESS&&database->remove_package_list(database,handle)==EFI_SUCCESS);
	/* A malformed duplicate must not publish any partial string package. */
	(void)build_list(list);
	for(size_t i=sizeof(efi_hii_package_list_header);i+3<length;i++)if(list[i]==EFI_HII_SIBT_DUPLICATE&&list[i+1]==STRING_FIRST&&!list[i+2]){
		list[i+1]=UINT8_MAX;
		list[i+2]=UINT8_MAX;
		break;
	}
	REQUIRE(database->new_package_list(database,(void*)list,image,&handle)==EFI_INVALID_PARAMETER);
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI HII string probe passed\r\n");
	return EFI_SUCCESS;
}

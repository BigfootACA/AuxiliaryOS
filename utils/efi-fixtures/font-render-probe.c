/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_font.h>
#include<efi/protocols/hii_string.h>
#include<efi/protocols/hii_package_list.h>
#include<limits.h>

typedef struct display_information{
	efi_graphics_output_blt_pixel foreground;
	efi_graphics_output_blt_pixel background;
	efi_font_info_mask mask;
	efi_hii_font_style style;
	uint16_t size;
	char16 name[16];
}display_information;

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_hii_font_protocol*fonts;
static efi_hii_database_protocol*database;
static efi_hii_string_protocol*strings;
static efi_hii_handle handle;
static efi_hii_handle extension_handle,simple_handle;
static efi_graphics_output_protocol*gop;
static efi_graphics_output_protocol_blt original_blt;
static unsigned callbacks;
static bool callback_failed;
static uintn_t*retired_columns;
static display_information information={{0,0,0,0},{5,6,7,0},0,0,3,L"Fixture"};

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
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"EFI Font render failure line ");
	(void)system_table->con_stdout->output_string(system_table->con_stdout,number+at+1);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"\r\n");
	return EFI_ABORTED;
}

#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

static efi_status install_font(efi_handle image){
	uint8_t bytes[256];
	efi_hii_package_list_header list={.guid={0x391cb910,0xf98a,0x46f9,{0x94,0xf5,0x77,0x5a,0x54,0x3e,0x89,0x1b}}};
	efi_hii_font_package_hdr header={
		.header={.type=EFI_HII_PACKAGE_FONTS},
		.hdr_size=sizeof(header)+sizeof(L"Fixture"),
		.glyph_block_offset=sizeof(header)+sizeof(L"Fixture"),
		.cell={3,3,0,1,4},
	};
	size_t at=sizeof(list);
	memcpy(bytes+at,&header,sizeof(header));
	at+=sizeof(header);
	memcpy(bytes+at,L"Fixture",sizeof(L"Fixture"));
	at+=sizeof(L"Fixture");
	static const uint8_t initial[]={
		EFI_HII_GIBT_SKIP1,31,EFI_HII_GIBT_GLYPH_DEFAULT,0,0,0,
		EFI_HII_GIBT_SKIP1,32,EFI_HII_GIBT_GLYPH_DEFAULT,0xa0,0x40,0xa0,EFI_HII_GIBT_DUPLICATE,'A',0,
	};
	memcpy(bytes+at,initial,sizeof(initial));
	at+=sizeof(initial);
	efi_hii_gibt_glyph_block c={{EFI_HII_GIBT_GLYPH},{2,2,1,-1,3}};
	memcpy(bytes+at,&c,sizeof(c));
	at+=sizeof(c);
	bytes[at++]=0x80;
	bytes[at++]=0x40;
	uint8_t skip=EFI_HII_GIBT_SKIP2;
	bytes[at++]=skip;
	uint16_t amount=0xfffd-'D';
	memcpy(bytes+at,&amount,sizeof(amount));
	at+=sizeof(amount);
	static const uint8_t replacement[]={EFI_HII_GIBT_GLYPH_DEFAULT,0xe0,0xa0,0xe0,EFI_HII_GIBT_END};
	memcpy(bytes+at,replacement,sizeof(replacement));
	at+=sizeof(replacement);
	header.header.length=at-sizeof(list);
	uint32_t end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(end);
	memcpy(bytes+at,&end,sizeof(end));
	at+=sizeof(end);
	list.length=at;
	memcpy(bytes,&list,sizeof(list));
	memcpy(bytes+sizeof(list),&header,sizeof(header));
	return database->new_package_list(database,(void*)bytes,image,&handle);
}

static efi_status install_extensions(efi_handle image){
	uint8_t bytes[256];
	efi_hii_package_list_header list={.guid={0x391cb911,0xf98a,0x46f9,{0x94,0xf5,0x77,0x5a,0x54,0x3e,0x89,0x1b}}};
	efi_hii_font_package_hdr header={
		.header={.type=EFI_HII_PACKAGE_FONTS},
		.hdr_size=sizeof(header)+sizeof(L"Fixture"),
		.glyph_block_offset=sizeof(header)+sizeof(L"Fixture"),
		.cell={3,3,0,1,4},
	};
	size_t at=sizeof(list)+sizeof(header);
	memcpy(bytes+at,L"Fixture",sizeof(L"Fixture"));
	at+=sizeof(L"Fixture");
	static const uint8_t initial[]={
		EFI_HII_GIBT_SKIP1,64,EFI_HII_GIBT_GLYPH_DEFAULT,0xe0,0xe0,0xe0,
		EFI_HII_GIBT_SKIP1,2,EFI_HII_GIBT_GLYPH_DEFAULT,0xa0,0x40,0,
	};
	memcpy(bytes+at,initial,sizeof(initial));
	at+=sizeof(initial);
	efi_hii_gibt_glyph_block negative={{EFI_HII_GIBT_GLYPH},{4,3,-1,1,4}};
	memcpy(bytes+at,&negative,sizeof(negative));
	at+=sizeof(negative);
	static const uint8_t ending[]={0xa0,0x40,0,EFI_HII_GIBT_GLYPH_DEFAULT,0x80,0x80,0x80,EFI_HII_GIBT_END};
	memcpy(bytes+at,ending,sizeof(ending));
	at+=sizeof(ending);
	header.header.length=at-sizeof(list);
	uint32_t end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(end);
	memcpy(bytes+at,&end,sizeof(end));
	at+=sizeof(end);
	list.length=at;
	memcpy(bytes,&list,sizeof(list));
	memcpy(bytes+sizeof(list),&header,sizeof(header));
	REQUIRE(database->new_package_list(database,(void*)bytes,image,&extension_handle)==EFI_SUCCESS);
	efi_narrow_glyph narrow[2]={{.weight='X',.glyph_col1={0x80}},{.weight=0x0301,.attrs=EFI_GLYPH_NON_SPACING,.glyph_col1={0x40}}};
	efi_hii_simple_font_package_hdr simple={
		.header={.length=sizeof(simple)+sizeof(narrow),.type=EFI_HII_PACKAGE_SIMPLE_FONTS},
		.narrow_glyphs_cnt=ARRAY_SIZE(narrow),
	};
	list.guid.data1++;
	list.length=sizeof(list)+sizeof(simple)+sizeof(narrow)+sizeof(end);
	memcpy(bytes,&list,sizeof(list));
	at=sizeof(list);
	memcpy(bytes+at,&simple,sizeof(simple));
	at+=sizeof(simple);
	memcpy(bytes+at,narrow,sizeof(narrow));
	at+=sizeof(narrow);
	memcpy(bytes+at,&end,sizeof(end));
	return database->new_package_list(database,(void*)bytes,image,&simple_handle);
}

static efi_status free_image(efi_image_output*image){
	REQUIRE(image&&boot->free_pool(image->image.bitmap)==EFI_SUCCESS&&boot->free_pool(image)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status glyph_test(void){
	efi_image_output*image=NULL;
	uintn_t baseline=99;
	REQUIRE(fonts->get_glyph(fonts,'A',(void*)&information,&image,&baseline)==EFI_SUCCESS&&image&&image->width==3&&image->height==3&&baseline==1);
	REQUIRE(!image->image.bitmap[0].red&&image->image.bitmap[1].red==7&&!image->image.bitmap[4].red);
	REQUIRE(fonts->get_glyph(fonts,'B',(void*)&information,&image,NULL)==EFI_INVALID_PARAMETER);
	REQUIRE(free_image(image)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(fonts->get_glyph(fonts,'C',(void*)&information,&image,&baseline)==EFI_SUCCESS&&image->width==2&&image->height==2&&baseline==0);
	REQUIRE(free_image(image)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(fonts->get_glyph(fonts,'Z',(void*)&information,&image,NULL)==EFI_WARN_UNKNOWN_GLYPH&&image);
	REQUIRE(free_image(image)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(fonts->get_glyph(fonts,'A',NULL,&image,NULL)==EFI_SUCCESS&&image->width==8&&image->height==19);
	REQUIRE(free_image(image)==EFI_SUCCESS);
	image=NULL;
	display_information scaled=information;
	scaled.size=6;
	scaled.style=EFI_HII_FONT_STYLE_BOLD;
	scaled.mask=EFI_FONT_INFO_RESIZE|EFI_FONT_INFO_RESTYLE;
	REQUIRE(fonts->get_glyph(fonts,'A',(void*)&scaled,&image,NULL)==EFI_SUCCESS&&image->width==6&&image->height==6);
	REQUIRE(free_image(image)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status enumeration_test(void){
	efi_font_handle cursor=NULL;
	efi_font_display_info*info=NULL;
	REQUIRE(fonts->get_font_info(fonts,&cursor,NULL,&info,NULL)==EFI_SUCCESS&&cursor&&info&&info->font_info.size==19);
	REQUIRE(boot->free_pool(info)==EFI_SUCCESS);
	REQUIRE(fonts->get_font_info(fonts,&cursor,NULL,NULL,NULL)==EFI_NOT_FOUND&&!cursor);
	REQUIRE(fonts->get_font_info(fonts,&cursor,(void*)&information,&info,L"ABDF")==EFI_SUCCESS&&info->font_info.size==3);
	REQUIRE(info->font_info.name[0]=='F'&&boot->free_pool(info)==EFI_SUCCESS);
	REQUIRE(fonts->get_font_info(fonts,&cursor,(void*)&information,NULL,L"AB")==EFI_NOT_FOUND&&!cursor);
	REQUIRE(fonts->get_font_info(fonts,&cursor,(void*)&information,NULL,L"Z")==EFI_NOT_FOUND);
	for(unsigned i=0;i<64;i++)REQUIRE(fonts->get_font_info(fonts,NULL,(void*)&information,NULL,L"AB")==EFI_SUCCESS);
	display_information invalid=information;
	invalid.mask=EFI_FONT_INFO_SYS_FONT|EFI_FONT_INFO_ANY_FONT;
	REQUIRE(fonts->get_font_info(fonts,&cursor,(void*)&invalid,&info,NULL)==EFI_INVALID_PARAMETER);
	cursor=(void*)UINTN_MAX;
	REQUIRE(fonts->get_font_info(fonts,&cursor,NULL,&info,NULL)==EFI_INVALID_PARAMETER);
	return EFI_SUCCESS;
}

static efi_status layout_edges(void){
	efi_graphics_output_blt_pixel pixels[8*19];
	efi_image_output existing={.width=8,.height=2,.image={.bitmap=pixels}},*image=&existing;
	efi_hii_row_info*rows=NULL;
	uintn_t count=0,columns[4];
	uint32_t flags=EFI_HII_OUT_FLAG_CLIP|EFI_HII_OUT_FLAG_CLIP_CLEAN_Y;
	REQUIRE(fonts->string_to_image(fonts,flags,L"D",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(count==1&&rows[0].line_height==2&&rows[0].baseline_offset==0&&columns[0]==0);
	REQUIRE(!pixels[0].red&&pixels[1].red==7&&!pixels[9].red&&boot->free_pool(rows)==EFI_SUCCESS);
	existing.width=1;
	existing.height=4;
	flags=EFI_HII_OUT_FLAG_CLIP|EFI_HII_OUT_FLAG_CLIP_CLEAN_X;
	REQUIRE(fonts->string_to_image(fonts,flags,L"FA",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(count==1&&rows[0].end_index==0&&rows[0].line_width==1&&columns[0]==0&&columns[1]==UINTN_MAX);
	REQUIRE(!pixels[0].red&&!pixels[1].red&&!pixels[2].red&&boot->free_pool(rows)==EFI_SUCCESS);
	existing.width=8;
	REQUIRE(fonts->string_to_image(fonts,0,L"EC",(void*)&information,&image,2,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(count==1&&columns[0]==1&&columns[1]==7&&pixels[1].red==0&&pixels[3].red==0&&boot->free_pool(rows)==EFI_SUCCESS);
	efi_image_output*allocated=NULL;
	REQUIRE(fonts->string_to_image(fonts,0,L"X\u0301X",NULL,&allocated,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(allocated->width==16&&allocated->height==19&&count==1&&columns[0]==0&&columns[1]==0&&columns[2]==8);
	REQUIRE(allocated->image.bitmap[0].red==192&&allocated->image.bitmap[1].red==192&&!allocated->image.bitmap[2].red);
	REQUIRE(boot->free_pool(rows)==EFI_SUCCESS&&free_image(allocated)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status layout_test(void){
	efi_image_output*image=NULL;
	efi_hii_row_info*rows=NULL;
	uintn_t count=0,columns[16];
	REQUIRE(fonts->string_to_image(fonts,0,L"AB\nA",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(image&&image->width==8&&image->height==8&&count==2&&rows[0].start_index==0&&rows[0].end_index==1&&rows[0].line_height==4);
	REQUIRE(rows[1].start_index==3&&rows[1].end_index==3&&columns[0]==0&&columns[1]==4&&columns[2]==UINTN_MAX&&columns[3]==0);
	REQUIRE(boot->free_pool(rows)==EFI_SUCCESS&&free_image(image)==EFI_SUCCESS);
	efi_graphics_output_blt_pixel pixels[8*12];
	for(unsigned i=0;i<ARRAY_SIZE(pixels);i++)pixels[i]=(efi_graphics_output_blt_pixel){10,20,30,0};
	efi_image_output existing={.width=8,.height=12,.image={.bitmap=pixels}};
	image=&existing;
	rows=NULL;
	REQUIRE(fonts->string_to_image(fonts,EFI_HII_OUT_FLAG_WRAP,L"A A",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(count==2&&rows[0].start_index==0&&rows[1].start_index==2&&columns[2]==0);
	REQUIRE(boot->free_pool(rows)==EFI_SUCCESS);
	existing.width=2;
	existing.height=4;
	for(unsigned i=0;i<ARRAY_SIZE(pixels);i++)pixels[i]=(efi_graphics_output_blt_pixel){10,20,30,0};
	efi_status status=fonts->string_to_image(
		fonts,EFI_HII_OUT_FLAG_CLIP|EFI_HII_OUT_FLAG_CLIP_CLEAN_X,L"A",(void*)&information,&image,0,0,&rows,&count,columns
	);
	REQUIRE(status==EFI_SUCCESS);
	REQUIRE(!count&&!rows&&columns[0]==UINTN_MAX);
	REQUIRE(pixels[0].red==30&&pixels[1].red==30);
	REQUIRE(fonts->string_to_image(fonts,EFI_HII_OUT_FLAG_CLIP,L"A",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS&&count==1);
	REQUIRE(!pixels[0].red&&pixels[1].red==7&&boot->free_pool(rows)==EFI_SUCCESS);
	existing.width=8;
	existing.height=2;
	for(unsigned i=0;i<ARRAY_SIZE(pixels);i++)pixels[i]=(efi_graphics_output_blt_pixel){10,20,30,0};
	status=fonts->string_to_image(
		fonts,EFI_HII_OUT_FLAG_CLIP|EFI_HII_OUT_FLAG_CLIP_CLEAN_Y,L"A",(void*)&information,&image,0,0,&rows,&count,columns
	);
	REQUIRE(status==EFI_SUCCESS);
	REQUIRE(!count&&!rows&&columns[0]==UINTN_MAX);
	REQUIRE(pixels[0].red==30&&pixels[7].red==30);
	existing.height=8;
	REQUIRE(fonts->string_to_image(fonts,EFI_HII_IGNORE_IF_NO_GLYPH,L"AZA",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(columns[0]==0&&columns[1]==UINTN_MAX&&columns[2]==4&&boot->free_pool(rows)==EFI_SUCCESS);
	REQUIRE(fonts->string_to_image(fonts,EFI_HII_IGNORE_LINE_BREAK,L"A\nA",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(count==1&&columns[1]==UINTN_MAX&&columns[2]==4&&boot->free_pool(rows)==EFI_SUCCESS);
	REQUIRE(fonts->string_to_image(fonts,0,L"\uf620A\uf621A",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(columns[0]==UINTN_MAX&&columns[1]==0&&columns[2]==UINTN_MAX&&columns[3]==4&&boot->free_pool(rows)==EFI_SUCCESS);
	REQUIRE(fonts->string_to_image(fonts,EFI_HII_OUT_FLAG_CLIP_CLEAN_X,L"A",NULL,&image,0,0,NULL,NULL,NULL)==EFI_INVALID_PARAMETER);
	status=fonts->string_to_image(
		fonts,EFI_HII_OUT_FLAG_WRAP|EFI_HII_OUT_FLAG_CLIP|EFI_HII_OUT_FLAG_CLIP_CLEAN_X,L"A",NULL,&image,0,0,NULL,NULL,NULL
	);
	REQUIRE(status==EFI_INVALID_PARAMETER);
	return EFI_SUCCESS;
}

static efi_status efiapi gop_hook(
	efi_graphics_output_protocol*protocol,efi_graphics_output_blt_pixel*buffer,efi_graphics_output_blt_operation operation,
	uintn_t sx,uintn_t sy,uintn_t dx,uintn_t dy,uintn_t width,uintn_t height,uintn_t delta
){
	callbacks++;
#ifdef EFI_FONT_GOP_FAULT
	*(volatile uint64_t*)0=1;
#endif
	if(protocol!=gop||width!=8||height!=4||delta!=32)callback_failed=true;
	if(operation==efi_blt_buffer_to_video&&retired_columns){
		if(boot->free_pool(retired_columns)!=EFI_SUCCESS)callback_failed=true;
		retired_columns=NULL;
	}
	void*pool=NULL;
	if(boot->alloc_pool(efi_bs_data,12,&pool)!=EFI_SUCCESS||boot->free_pool(pool)!=EFI_SUCCESS)callback_failed=true;
	return original_blt(protocol,buffer,operation,sx,sy,dx,dy,width,height,delta);
}

static efi_status string_id_test(void){
	efi_string_id id=0;
	struct{efi_hii_font_style style;uint16_t size;char16 name[8];}font={0,3,L"Fixture"};
	REQUIRE(strings->new_string(strings,handle,&id,"en-US",L"English",L"AB",(void*)&font)==EFI_SUCCESS);
	efi_image_output*image=NULL;
	efi_hii_row_info*rows=NULL;
	uintn_t count=0,columns[2];
	REQUIRE(fonts->string_id_to_image(fonts,0,handle,id,"en-US",NULL,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(image&&image->width==8&&image->height==4&&count==1&&columns[0]==0&&columns[1]==4);
	REQUIRE(boot->free_pool(rows)==EFI_SUCCESS&&free_image(image)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(fonts->string_id_to_image(fonts,0,handle,id,NULL,NULL,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(image->width==8&&count==1&&boot->free_pool(rows)==EFI_SUCCESS&&free_image(image)==EFI_SUCCESS);
	image=NULL;
	static const efi_guid global={0x8be4df61,0x93ca,0x11d2,{0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c}};
	uint32_t attributes=EFI_VARIABLE_NON_VOLATILE|EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS;
	efi_runtime_services*runtime=system_table->runtime_services;
	REQUIRE(runtime->set_var(L"PlatformLang",&global,attributes,sizeof("en-GB"),"en-GB")==EFI_SUCCESS);
	REQUIRE(fonts->string_id_to_image(fonts,0,handle,id,NULL,NULL,&image,0,0,NULL,NULL,NULL)==EFI_SUCCESS);
	REQUIRE(free_image(image)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(runtime->set_var(L"PlatformLang",&global,attributes,sizeof("fr-FR"),"fr-FR")==EFI_SUCCESS);
	REQUIRE(fonts->string_id_to_image(fonts,0,handle,id,NULL,NULL,&image,0,0,NULL,NULL,NULL)==EFI_INVALID_LANGUAGE&&!image);
	REQUIRE(fonts->string_id_to_image(fonts,0,handle,id,"en-US",NULL,&image,0,0,NULL,NULL,NULL)==EFI_SUCCESS);
	REQUIRE(free_image(image)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(runtime->set_var(L"PlatformLang",&global,attributes,5,"en-US")==EFI_SUCCESS);
	REQUIRE(fonts->string_id_to_image(fonts,0,handle,id,NULL,NULL,&image,0,0,NULL,NULL,NULL)==EFI_INVALID_LANGUAGE&&!image);
	REQUIRE(runtime->set_var(L"PlatformLang",&global,0,0,NULL)==EFI_SUCCESS);
	REQUIRE(fonts->string_id_to_image(fonts,0,handle,id,"fr-FR",NULL,&image,0,0,NULL,NULL,NULL)==EFI_INVALID_LANGUAGE);
	static const efi_guid gop_guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&gop_guid,NULL,(void**)&gop)==EFI_SUCCESS);
	efi_graphics_output_blt_pixel background={30,40,50,0};
	REQUIRE(gop->blt(gop,&background,efi_blt_video_fill,0,0,30,30,8,4,0)==EFI_SUCCESS);
	efi_image_output target={.width=gop->mode->info->width,.height=gop->mode->info->height,.image={.screen=gop}};
	image=&target;
	original_blt=gop->blt;
	gop->blt=gop_hook;
	efi_status status=fonts->string_to_image(
		fonts,EFI_HII_DIRECT_TO_SCREEN|EFI_HII_OUT_FLAG_TRANSPARENT,L"AB",(void*)&information,&image,30,30,&rows,&count,columns
	);
	gop->blt=original_blt;
	REQUIRE(status==EFI_SUCCESS&&callbacks==2&&!callback_failed&&count==1&&boot->free_pool(rows)==EFI_SUCCESS);
	efi_graphics_output_blt_pixel readback[32];
	REQUIRE(gop->blt(gop,readback,efi_blt_video_to_blt_buffer,30,30,0,0,8,4,0)==EFI_SUCCESS);
	REQUIRE(!readback[0].red&&!readback[0].green&&!readback[0].blue&&readback[1].red==50&&readback[3].red==50);
	uintn_t*columns_pool=NULL;
	REQUIRE(boot->alloc_pool(efi_bs_data,2*sizeof(*columns_pool),(void**)&columns_pool)==EFI_SUCCESS);
	retired_columns=columns_pool;
	rows=(void*)UINTN_MAX;
	count=UINTN_MAX;
	gop->blt=gop_hook;
	status=fonts->string_to_image(
		fonts,EFI_HII_DIRECT_TO_SCREEN|EFI_HII_OUT_FLAG_TRANSPARENT,L"AB",(void*)&information,&image,30,30,&rows,&count,columns_pool
	);
	gop->blt=original_blt;
	/* FreePool returns the callback's temporary buffer to conventional RAM;
	 * after its scratch reuse finishes, the same physical output remains valid. */
	REQUIRE(status==EFI_SUCCESS&&!retired_columns&&rows&&rows!=(void*)UINTN_MAX&&count==1&&!callback_failed);
	REQUIRE(columns_pool[0]==columns[0]&&columns_pool[1]==columns[1]);
	REQUIRE(boot->free_pool(rows)==EFI_SUCCESS&&boot->free_pool(columns_pool)==EFI_INVALID_PARAMETER);
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
	static const efi_guid font_guid=EFI_HII_FONT_PROTOCOL_GUID,database_guid=EFI_HII_DATABASE_PROTOCOL_GUID,string_guid=EFI_HII_STRING_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&font_guid,NULL,(void**)&fonts)==EFI_SUCCESS&&fonts);
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS&&database);
	REQUIRE(boot->locate_proto(&string_guid,NULL,(void**)&strings)==EFI_SUCCESS&&strings);
	REQUIRE(install_font(image)==EFI_SUCCESS&&install_extensions(image)==EFI_SUCCESS);
	REQUIRE(glyph_test()==EFI_SUCCESS&&enumeration_test()==EFI_SUCCESS&&layout_test()==EFI_SUCCESS&&layout_edges()==EFI_SUCCESS);
	REQUIRE(string_id_test()==EFI_SUCCESS);
	REQUIRE(database->remove_package_list(database,handle)==EFI_SUCCESS);
	REQUIRE(database->remove_package_list(database,extension_handle)==EFI_SUCCESS&&database->remove_package_list(database,simple_handle)==EFI_SUCCESS);
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI Font rendering probe passed\r\n");
	return EFI_SUCCESS;
}

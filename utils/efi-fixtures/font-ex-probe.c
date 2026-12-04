/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"font-generator-contract.h"
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_string.h>
#include<efi/protocols/loaded_image.h>
#include<limits.h>

extern const uint8_t _binary_font_generator_driver_efi_start[],_binary_font_generator_driver_efi_end[];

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
static efi_hii_font_ex_protocol*fonts;
static efi_hii_font_protocol*base_fonts;
static efi_hii_database_protocol*database;
static efi_hii_string_protocol*strings;
static font_generator_contract contract;
static efi_hii_handle handles[64];
static unsigned handle_count,notifications,screen_calls;
static bool failed;
static efi_graphics_output_protocol*gop;
static efi_graphics_output_protocol_blt original_blt;
static display_information information={{20,100,200,0},{4,6,8,0},0,0,3,L"Generator"};

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

static efi_status failure(unsigned line){
	char16 number[16]={0};
	unsigned at=14;
	do{
		number[at--]='0'+line%10;
		line/=10;
	}while(line);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"EFI FontEx failure line ");
	(void)system_table->con_stdout->output_string(system_table->con_stdout,number+at+1);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"\r\n");
	return EFI_ABORTED;
}

#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

static efi_status efiapi notify(
	uint8_t type,const efi_guid*guid,const efi_hii_package_header*package,efi_hii_handle handle,efi_hii_database_notify_type action
){
	(void)guid;
	if(type!=EFI_HII_PACKAGE_FONTS||!package||action!=EFI_HII_DATABASE_NOTIFY_NEW_PACK||handle_count==ARRAY_SIZE(handles))failed=true;
	else handles[handle_count++]=handle;
	notifications++;
	efi_hii_glyph_info cell={0};
	if(fonts->get_glyph_info(fonts,'Q',(void*)&information,&cell)!=EFI_SUCCESS||cell.width!=3)failed=true;
	return EFI_SUCCESS;
}

static efi_status free_image(efi_image_output*image){
	REQUIRE(image&&boot->free_pool(image->image.bitmap)==EFI_SUCCESS&&boot->free_pool(image)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status efiapi screen_hook(
	efi_graphics_output_protocol*this,efi_graphics_output_blt_pixel*buffer,efi_graphics_output_blt_operation operation,
	uintn_t sx,uintn_t sy,uintn_t dx,uintn_t dy,uintn_t width,uintn_t height,uintn_t delta
){
	screen_calls++;
	if(this!=gop||width!=5||height!=4||delta!=20)failed=true;
	return original_blt(this,buffer,operation,sx,sy,dx,dy,width,height,delta);
}

static efi_status geometry_test(void){
	efi_hii_glyph_info cell={0};
	REQUIRE(fonts->get_glyph_info(fonts,'A',NULL,&cell)==EFI_INVALID_PARAMETER);
	REQUIRE(fonts->get_glyph_info(fonts,'A',(void*)&information,NULL)==EFI_INVALID_PARAMETER);
	REQUIRE(fonts->get_glyph_info(fonts,'Q',(void*)&information,&cell)==EFI_SUCCESS);
	REQUIRE(cell.width==3&&cell.height==3&&cell.offset_x==-1&&cell.offset_y==1&&cell.advance_x==4);
	REQUIRE(contract.generates==1&&!contract.draws&&contract.rejected_calls==1&&notifications==1&&!contract.failed&&!failed);
	REQUIRE(fonts->get_glyph_info(fonts,'Q',(void*)&information,&cell)==EFI_SUCCESS&&contract.generates==1&&!contract.draws);
	return EFI_SUCCESS;
}

static efi_status glyph_test(void){
	efi_image_output*image=NULL;
	uintn_t baseline=99;
	REQUIRE(fonts->get_glyph_ex(fonts,'A',NULL,&image,&baseline)==EFI_SUCCESS&&image->width==8&&image->height==19);
	REQUIRE(free_image(image)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(fonts->get_glyph_ex(fonts,'Q',(void*)&information,&image,&baseline)==EFI_SUCCESS&&image->width==3&&image->height==3&&baseline==1);
	REQUIRE(image->image.bitmap[0].red==200&&image->image.bitmap[1].red==104&&image->image.bitmap[2].red==8);
	REQUIRE(contract.generates==1&&contract.draws==3&&!contract.failed);
	REQUIRE(free_image(image)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(base_fonts->get_glyph(base_fonts,'Q',(void*)&information,&image,NULL)==EFI_UNSUPPORTED&&!image);
	efi_font_handle cursor=NULL;
	efi_font_display_info*info=NULL;
	REQUIRE(fonts->get_font_info_ex(fonts,&cursor,(void*)&information,&info,NULL)==EFI_SUCCESS&&cursor&&info->font_info.size==3);
	REQUIRE(boot->free_pool(info)==EFI_SUCCESS);
	REQUIRE(fonts->get_font_info_ex(fonts,&cursor,(void*)&information,NULL,NULL)==EFI_NOT_FOUND&&!cursor);
	return EFI_SUCCESS;
}

static efi_status text_test(void){
	efi_graphics_output_blt_pixel pixels[20*12];
	for(unsigned i=0;i<ARRAY_SIZE(pixels);i++)pixels[i]=(efi_graphics_output_blt_pixel){40,60,80,0};
	efi_image_output destination={.width=20,.height=12,.image={.bitmap=pixels}},*image=&destination;
	efi_hii_row_info*rows=NULL;
	uintn_t count=0,columns[8];
	REQUIRE(fonts->string_to_image_ex(fonts,EFI_HII_OUT_FLAG_TRANSPARENT,L"QRQ",(void*)&information,&image,2,1,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(count==1&&rows[0].end_index==2&&rows[0].line_height==4&&columns[0]==1&&columns[1]==5&&columns[2]==9);
	REQUIRE(pixels[21].red==200&&pixels[22].red==140&&pixels[23].red==80&&pixels[24].red==80&&pixels[20].red==80);
	REQUIRE(boot->free_pool(rows)==EFI_SUCCESS&&contract.generates==2&&notifications==2&&!contract.failed&&!failed);
	destination.width=1;
	destination.height=4;
	pixels[0]=(efi_graphics_output_blt_pixel){40,60,80,0};
	uint32_t flags=EFI_HII_OUT_FLAG_CLIP|EFI_HII_OUT_FLAG_CLIP_CLEAN_X;
	REQUIRE(fonts->string_to_image_ex(fonts,flags,L"Q",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(!count&&!rows&&columns[0]==UINTN_MAX&&pixels[0].red==80);
	destination.width=20;
	destination.height=2;
	flags=EFI_HII_OUT_FLAG_CLIP|EFI_HII_OUT_FLAG_CLIP_CLEAN_Y;
	REQUIRE(fonts->string_to_image_ex(fonts,flags,L"Q",(void*)&information,&image,0,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(!count&&!rows&&columns[0]==UINTN_MAX);
	destination.height=12;
	REQUIRE(fonts->string_to_image_ex(fonts,EFI_HII_IGNORE_IF_NO_GLYPH,L"Q?Q",(void*)&information,&image,1,0,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(count==1&&columns[0]==0&&columns[1]==UINTN_MAX&&columns[2]==4&&boot->free_pool(rows)==EFI_SUCCESS);
	struct{efi_hii_font_style style;uint16_t size;char16 name[16];}font={0,3,L"Generator"};
	efi_string_id id=0;
	REQUIRE(strings->new_string(strings,handles[0],&id,"en-US",L"English",L"QR",(void*)&font)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(fonts->string_id_to_image_ex(fonts,0,handles[0],id,NULL,NULL,&image,1,1,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(image->width==9&&image->height==5&&count==1&&columns[0]==0&&columns[1]==4);
	REQUIRE(boot->free_pool(rows)==EFI_SUCCESS&&free_image(image)==EFI_SUCCESS);
	image=NULL;
	REQUIRE(fonts->string_id_to_image_ex(fonts,0,handles[0],(efi_string_id)(id|UINT64_C(0x10000)),NULL,NULL,&image,1,1,&rows,&count,columns)==EFI_SUCCESS);
	REQUIRE(image->width==9&&image->height==5&&count==1&&columns[0]==0&&columns[1]==4);
	REQUIRE(boot->free_pool(rows)==EFI_SUCCESS&&free_image(image)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status screen_test(void){
	static const efi_guid gop_guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&gop_guid,NULL,(void**)&gop)==EFI_SUCCESS);
	efi_graphics_output_blt_pixel background={40,60,80,0};
	REQUIRE(gop->blt(gop,&background,efi_blt_video_fill,0,0,29,30,5,4,0)==EFI_SUCCESS);
	efi_image_output destination={.width=gop->mode->info->width,.height=gop->mode->info->height,.image={.screen=gop}},*image=&destination;
	original_blt=gop->blt;
	gop->blt=screen_hook;
	efi_status status=fonts->string_to_image_ex(
		fonts,EFI_HII_DIRECT_TO_SCREEN|EFI_HII_OUT_FLAG_TRANSPARENT,L"Q",(void*)&information,&image,30,30,NULL,NULL,NULL
	);
	gop->blt=original_blt;
	REQUIRE(status==EFI_SUCCESS&&screen_calls==2&&!failed);
	efi_graphics_output_blt_pixel pixels[20];
	REQUIRE(gop->blt(gop,pixels,efi_blt_video_to_blt_buffer,29,30,0,0,5,4,0)==EFI_SUCCESS);
	REQUIRE(pixels[0].red==200&&pixels[1].red==140&&pixels[2].red==80&&pixels[4].red==80);
	return EFI_SUCCESS;
}

static efi_status transformed_test(void){
	display_information requested=information;
	requested.size=6;
	requested.mask=EFI_FONT_INFO_RESIZE;
	efi_image_output*image=NULL;
	unsigned generated=contract.generates;
	REQUIRE(fonts->get_glyph_ex(fonts,'Q',(void*)&requested,&image,NULL)==EFI_SUCCESS);
	REQUIRE(image->width==6&&image->height==6&&contract.generates==generated+1&&free_image(image)==EFI_SUCCESS&&!contract.failed);
	efi_graphics_output_blt_pixel pixels[8*8];
	for(unsigned i=0;i<ARRAY_SIZE(pixels);i++)pixels[i]=(efi_graphics_output_blt_pixel){20,40,(uint8_t)(i*3),0};
	efi_image_output destination={.width=8,.height=8,.image={.bitmap=pixels}};
	image=&destination;
	REQUIRE(fonts->string_to_image_ex(fonts,EFI_HII_OUT_FLAG_TRANSPARENT,L"Q",(void*)&requested,&image,1,0,NULL,NULL,NULL)==EFI_SUCCESS);
	REQUIRE(pixels[0].red==200&&pixels[1].red==102&&pixels[2].red==6&&pixels[9].red==200&&pixels[10].red==30);
	REQUIRE(contract.generates==generated+1&&!contract.failed);
	requested=information;
	requested.style=EFI_HII_FONT_STYLE_BOLD;
	requested.mask=EFI_FONT_INFO_RESTYLE;
	efi_hii_glyph_info cell={0};
	REQUIRE(fonts->get_glyph_info(fonts,'Q',(void*)&requested,&cell)==EFI_SUCCESS&&cell.width==3);
	/* Geometry may use the existing reshapable cell; rendering must use the exact generator style. */
	image=NULL;
	REQUIRE(fonts->get_glyph_ex(fonts,'Q',(void*)&requested,&image,NULL)==EFI_SUCCESS&&contract.generates==generated+2);
	REQUIRE(free_image(image)==EFI_SUCCESS&&!contract.failed);
	requested=information;
	memset(requested.name,0,sizeof(requested.name));
	memcpy(requested.name,L"sysdefault",sizeof(L"sysdefault"));
	requested.size=19;
	generated=contract.generates;
	REQUIRE(fonts->get_glyph_info(fonts,0x4f60,(void*)&requested,&cell)==EFI_SUCCESS&&cell.width==19&&contract.generates==generated+1);
	requested.size=6;
	requested.mask=EFI_FONT_INFO_RESIZE;
	image=NULL;
	REQUIRE(fonts->get_glyph_ex(fonts,0x4f60,(void*)&requested,&image,NULL)==EFI_SUCCESS&&image->width==6&&contract.generates==generated+2);
	REQUIRE(free_image(image)==EFI_SUCCESS&&!contract.failed);
	return EFI_SUCCESS;
}

static efi_status package_test(void){
	uintn_t size=0;
	REQUIRE(database->export_package_lists(database,handles[0],&size,NULL)==EFI_BUFFER_TOO_SMALL&&size);
	void*bytes=NULL;
	REQUIRE(boot->alloc_pool(efi_bs_data,size,&bytes)==EFI_SUCCESS);
	REQUIRE(database->export_package_lists(database,handles[0],&size,bytes)==EFI_SUCCESS);
	REQUIRE(database->remove_package_list(database,handles[0])==EFI_SUCCESS);
	efi_hii_handle copy=NULL;
	REQUIRE(database->new_package_list(database,bytes,NULL,&copy)==EFI_SUCCESS&&copy);
	REQUIRE(boot->free_pool(bytes)==EFI_SUCCESS);
	unsigned generated=contract.generates;
	efi_hii_glyph_info cell={0};
	REQUIRE(fonts->get_glyph_info(fonts,'Q',(void*)&information,&cell)==EFI_SUCCESS&&contract.generates==generated);
	return EFI_SUCCESS;
}

static efi_status errors_test(void){
	efi_hii_glyph_info cell={9,9,9,9,9};
	contract.mode=FONT_GENERATOR_FAIL;
	REQUIRE(fonts->get_glyph_info(fonts,'S',(void*)&information,&cell)==EFI_DEVICE_ERROR&&cell.width==9);
	contract.mode=FONT_GENERATOR_BAD_BLOCK;
	REQUIRE(fonts->get_glyph_info(fonts,'T',(void*)&information,&cell)==EFI_INVALID_PARAMETER&&cell.width==9);
	contract.mode=FONT_GENERATOR_BAD_IMAGE;
	efi_image_output*image=NULL;
	REQUIRE(fonts->get_glyph_ex(fonts,'Q',(void*)&information,&image,NULL)==EFI_INVALID_PARAMETER&&!image);
	contract.mode=FONT_GENERATOR_REMOVE;
	REQUIRE(fonts->get_glyph_info(fonts,'U',(void*)&information,&cell)==EFI_MEDIA_CHANGED&&cell.width==9);
	REQUIRE(boot->unload_image(contract.driver)==EFI_SUCCESS&&contract.unloads==1&&!contract.failed);
	REQUIRE(fonts->get_glyph_info(fonts,'Q',(void*)&information,&cell)==EFI_SUCCESS);
	REQUIRE(fonts->get_glyph_ex(fonts,'Q',(void*)&information,&image,NULL)==EFI_UNSUPPORTED&&!image);
	char16*missing=NULL;
	REQUIRE(boot->alloc_pool(efi_bs_data,2049*sizeof(*missing),(void**)&missing)==EFI_SUCCESS);
	for(unsigned i=0;i<2048;i++)missing[i]='?';
	missing[2048]=0;
	REQUIRE(fonts->string_to_image_ex(fonts,EFI_HII_IGNORE_IF_NO_GLYPH,missing,(void*)&information,&image,0,0,NULL,NULL,NULL)==EFI_SUCCESS);
	REQUIRE(image&&image->width==1&&boot->free_pool(missing)==EFI_SUCCESS&&free_image(image)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
	static const efi_guid ex_guid=EFI_HII_FONT_EX_PROTOCOL_GUID,font_guid=EFI_HII_FONT_PROTOCOL_GUID;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID,string_guid=EFI_HII_STRING_PROTOCOL_GUID,loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&ex_guid,NULL,(void**)&fonts)==EFI_SUCCESS);
	REQUIRE(boot->locate_proto(&font_guid,NULL,(void**)&base_fonts)==EFI_SUCCESS);
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS);
	REQUIRE(boot->locate_proto(&string_guid,NULL,(void**)&strings)==EFI_SUCCESS);
	efi_handle driver=NULL;
	size_t size=_binary_font_generator_driver_efi_end-_binary_font_generator_driver_efi_start;
	REQUIRE(boot->load_image(false,image,NULL,(void*)_binary_font_generator_driver_efi_start,size,&driver)==EFI_SUCCESS);
	efi_loaded_image_protocol*loaded=NULL;
	REQUIRE(boot->handle_proto(driver,&loaded_guid,(void**)&loaded)==EFI_SUCCESS);
	loaded->load_options=&contract;
	loaded->load_options_size=sizeof(contract);
	REQUIRE(boot->start_image(driver,NULL,NULL)==EFI_SUCCESS&&contract.driver==driver);
	efi_handle registration=NULL;
	REQUIRE(database->register_package_notify(database,EFI_HII_PACKAGE_FONTS,NULL,notify,EFI_HII_DATABASE_NOTIFY_NEW_PACK,&registration)==EFI_SUCCESS);
#ifdef EFI_FONT_EX_FAULT
	contract.mode=FONT_GENERATOR_FAULT;
#endif
	REQUIRE(geometry_test()==EFI_SUCCESS);
#ifdef EFI_FONT_EX_IMAGE_FAULT
	contract.mode=FONT_GENERATOR_IMAGE_FAULT;
#endif
	REQUIRE(glyph_test()==EFI_SUCCESS&&text_test()==EFI_SUCCESS&&screen_test()==EFI_SUCCESS&&transformed_test()==EFI_SUCCESS);
	REQUIRE(package_test()==EFI_SUCCESS&&errors_test()==EFI_SUCCESS);
	REQUIRE(database->unregister_package_notify(database,registration)==EFI_SUCCESS&&!failed);
	for(unsigned i=0;i<handle_count;i++){
		efi_status status=database->remove_package_list(database,handles[i]);
		REQUIRE(status==EFI_SUCCESS||status==EFI_NOT_FOUND);
	}
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI FontEx and generator probe passed\r\n");
	return EFI_SUCCESS;
}

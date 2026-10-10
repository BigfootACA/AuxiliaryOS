/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-decoder-contract.h"
#include"image-ex-data.h"
#include"image-codec-data.h"
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_image_ex.h>
#include<efi/protocols/hii_package_list.h>
#include<efi/protocols/loaded_image.h>

extern const uint8_t _binary_image_decoder_driver_efi_start[],_binary_image_decoder_driver_efi_end[];

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_hii_database_protocol*database;
static efi_hii_image_ex_protocol*images;
static efi_hii_image_decoder_protocol*decoder;
static const efi_guid list_guid={0xc4f95879,0x652f,0x4d65,{0x99,0x3f,0x54,0xf4,0x27,0x8f,0xc9,0x46}};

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

static bool equal(const void*a,const void*b,size_t size){
	const uint8_t*x=a,*y=b;
	for(size_t i=0;i<size;i++)if(x[i]!=y[i])return false;
	return true;
}

static efi_status failure(unsigned line){
	char16 number[16]={0};
	unsigned at=14;
	do{
		number[at--]='0'+line%10;
		line/=10;
	}while(line);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"EFI ImageEx failure line ");
	(void)system_table->con_stdout->output_string(system_table->con_stdout,number+at+1);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"\r\n");
	return EFI_ABORTED;
}

#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

static efi_status decoder_test(void){
	efi_guid*names=NULL;
	struct{uint16_t count;uint8_t guard[6];}output={0,{1,2,3,4,5,6}};
	REQUIRE(decoder->get_name(decoder,&names,&output.count)==EFI_SUCCESS&&names&&output.count==2&&output.guard[0]==1&&output.guard[5]==6);
	static const efi_guid png=EFI_HII_IMAGE_DECODER_NAME_PNG_GUID,jpeg=EFI_HII_IMAGE_DECODER_NAME_JPEG_GUID;
	REQUIRE(equal(names,&png,sizeof(png))&&equal(names+1,&jpeg,sizeof(jpeg)));
	REQUIRE(boot->free_pool(names)==EFI_INVALID_PARAMETER);
	efi_image_decoder_info*info=NULL;
	REQUIRE(decoder->get_info(decoder,image_alpha_png,sizeof(image_alpha_png),&info)==EFI_SUCCESS&&info);
	REQUIRE(info->width==2&&info->height==1&&info->color==EFI_IMAGE_DECODER_RGBA&&info->depth==32&&info->size==48);
	REQUIRE(((efi_image_decoder_png_info*)info)->channels==4&&boot->free_pool(info)==EFI_SUCCESS);
	REQUIRE(decoder->get_info(decoder,image_fixture_jpeg,sizeof(image_fixture_jpeg),&info)==EFI_SUCCESS&&info->width==2&&info->height==2);
	REQUIRE(info->color==EFI_IMAGE_DECODER_RGB&&info->depth==24&&boot->free_pool(info)==EFI_SUCCESS);
	REQUIRE(decoder->get_info(decoder,image_progressive_jpeg,sizeof(image_progressive_jpeg),&info)==EFI_SUCCESS&&info);
	REQUIRE(((efi_image_decoder_jpeg_info*)info)->scan==EFI_IMAGE_JPEG_PROGRESSIVE&&boot->free_pool(info)==EFI_SUCCESS);
	efi_image_output*allocated=NULL;
	REQUIRE(decoder->decode(decoder,image_progressive_jpeg,sizeof(image_progressive_jpeg),&allocated,false)==EFI_UNSUPPORTED&&!allocated);
	REQUIRE(decoder->decode(decoder,image_fixture_png,sizeof(image_fixture_png),&allocated,false)==EFI_SUCCESS&&allocated);
	REQUIRE(allocated->width==2&&allocated->height==2&&allocated->image.bitmap[0].red==17);
	REQUIRE(boot->free_pool(allocated->image.bitmap)==EFI_SUCCESS&&boot->free_pool(allocated)==EFI_SUCCESS);
	efi_graphics_output_blt_pixel pixels[]={{20,20,20,0},{20,20,20,0}};
	efi_image_output target={.width=2,.height=1,.image={.bitmap=pixels}};
	efi_image_output*pointer=&target;
	REQUIRE(decoder->decode(decoder,image_alpha_png,sizeof(image_alpha_png),&pointer,true)==EFI_SUCCESS&&pointer==&target);
	REQUIRE(pixels[0].red==20&&pixels[0].green==20&&pixels[0].blue==20&&pixels[1].red==110&&pixels[1].green==35&&pixels[1].blue==60);
	REQUIRE(decoder->decode(decoder,image_alpha_png,sizeof(image_alpha_png),&pointer,false)==EFI_SUCCESS&&pixels[0].red==200&&pixels[1].red==200);
	REQUIRE(decoder->decode(decoder,NULL,0,&pointer,false)==EFI_INVALID_PARAMETER);
	REQUIRE(decoder->decode(decoder,"bad",3,&pointer,false)==EFI_UNSUPPORTED);
	REQUIRE(decoder->get_info(decoder,image_fixture_png,8,&info)==EFI_INVALID_PARAMETER);
	return EFI_SUCCESS;
}

static efi_status make_list(const void*raw,size_t size,uint8_t type,efi_hii_handle*handle){
	uint8_t bytes[1024];
	efi_hii_package_list_header header={.guid=list_guid};
	efi_hii_image_package_hdr package={
		.header={.length=sizeof(package)+1+sizeof(uint32_t)+size+1,.type=EFI_HII_PACKAGE_IMAGES},
		.image_info_offset=sizeof(package),
	};
	size_t at=sizeof(header);
	memcpy(bytes+at,&package,sizeof(package));
	at+=sizeof(package);
	bytes[at++]=type;
	uint32_t length=size;
	memcpy(bytes+at,&length,sizeof(length));
	at+=sizeof(length);
	memcpy(bytes+at,raw,size);
	at+=size;
	bytes[at++]=EFI_HII_IIBT_END;
	uint32_t end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(end);
	memcpy(bytes+at,&end,sizeof(end));
	at+=sizeof(end);
	header.length=at;
	memcpy(bytes,&header,sizeof(header));
	return database->new_package_list(database,(void*)bytes,NULL,handle);
}

static efi_status image_ex_test(void){
	efi_hii_handle handle=NULL;
	REQUIRE(make_list(image_fixture_png,sizeof(image_fixture_png),EFI_HII_IIBT_IMAGE_PNG,&handle)==EFI_SUCCESS);
	efi_image_output geometry={.width=99,.height=99,.image={.bitmap=(void*)1}};
	REQUIRE(images->get_image_info(images,handle,1,&geometry)==EFI_SUCCESS&&geometry.width==2&&geometry.height==2&&!geometry.image.bitmap);
	efi_image_input input;
	REQUIRE(images->get_image(images,handle,1,&input)==EFI_SUCCESS&&input.width==2&&input.bitmap[0].red==17);
	efi_image_id id=0;
	REQUIRE(images->new_image(images,handle,&id,&input)==EFI_SUCCESS&&id==2);
	REQUIRE(images->set_image(images,handle,id,&input)==EFI_SUCCESS);
	efi_image_output*output=NULL;
	REQUIRE(images->draw_image(images,0,&input,&output,0,0)==EFI_SUCCESS&&output);
	REQUIRE(boot->free_pool(output->image.bitmap)==EFI_SUCCESS&&boot->free_pool(output)==EFI_SUCCESS);
	output=NULL;
	REQUIRE(images->draw_image_id(images,0,handle,id,&output,1,1)==EFI_SUCCESS&&output&&output->width==3&&output->height==3);
	REQUIRE(boot->free_pool(output->image.bitmap)==EFI_SUCCESS&&boot->free_pool(output)==EFI_SUCCESS);
	REQUIRE(images->get_image_info(images,handle,0,&geometry)==EFI_INVALID_PARAMETER);
	REQUIRE(database->remove_package_list(database,handle)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

static efi_status load_driver(efi_handle parent,image_decoder_contract*contract){
	efi_handle driver=NULL;
	uintn_t size=(uintn_t)(_binary_image_decoder_driver_efi_end-_binary_image_decoder_driver_efi_start);
	efi_status status=boot->load_image(false,parent,NULL,(void*)_binary_image_decoder_driver_efi_start,size,&driver);
	if(status!=EFI_SUCCESS)return status;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	status=boot->handle_proto(driver,&loaded_guid,(void**)&loaded);
	if(status!=EFI_SUCCESS)return status;
	loaded->load_options=contract;
	loaded->load_options_size=sizeof(*contract);
	return boot->start_image(driver,NULL,NULL);
}

static efi_status external_test(efi_handle parent){
	efi_hii_handle handle=NULL;
	REQUIRE(make_list(image_progressive_jpeg,sizeof(image_progressive_jpeg),EFI_HII_IIBT_IMAGE_JPEG,&handle)==EFI_SUCCESS);
	efi_image_input input;
	REQUIRE(images->get_image(images,handle,1,&input)==EFI_UNSUPPORTED);
	image_decoder_contract*a=NULL,*b=NULL;
	REQUIRE(boot->alloc_pool(efi_bs_data,sizeof(*a),(void**)&a)==EFI_SUCCESS&&boot->alloc_pool(efi_bs_data,sizeof(*b),(void**)&b)==EFI_SUCCESS);
	memset(a,0,sizeof(*a));
	memset(b,0,sizeof(*b));
	REQUIRE(load_driver(parent,a)==EFI_SUCCESS&&load_driver(parent,b)==EFI_SUCCESS);
#ifdef EFI_IMAGE_EX_FAULT
	a->mode=DECODER_FIXTURE_FAULT;
	(void)images->get_image(images,handle,1,&input);
	return EFI_COMPROMISED_DATA;
#endif
	efi_image_output geometry;
	REQUIRE(images->get_image_info(images,handle,1,&geometry)==EFI_SUCCESS&&geometry.width==2&&geometry.height==2&&!geometry.image.bitmap);
	REQUIRE(a->infos==1&&b->infos==0&&!a->failed);
	REQUIRE(images->get_image(images,handle,1,&input)==EFI_SUCCESS&&input.width==2&&input.bitmap[0].red==17&&a->decodes==1&&!b->decodes);
	efi_graphics_output_protocol*gop=NULL;
	static const efi_guid gop_guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&gop_guid,NULL,(void**)&gop)==EFI_SUCCESS);
	efi_image_output screen={.width=gop->mode->info->width,.height=gop->mode->info->height,.image={.screen=gop}};
	efi_image_output*target=&screen;
	REQUIRE(images->draw_image_id(images,EFI_HII_DIRECT_TO_SCREEN,handle,1,&target,20,20)==EFI_SUCCESS&&a->decodes==2);
	efi_graphics_output_blt_pixel pixels[4];
	REQUIRE(gop->blt(gop,pixels,efi_blt_video_to_blt_buffer,20,20,0,0,2,2,0)==EFI_SUCCESS&&pixels[0].red==17);
	a->mode=DECODER_FIXTURE_FAIL;
	REQUIRE(images->get_image(images,handle,1,&input)==EFI_DEVICE_ERROR&&a->decodes==3&&!b->decodes);
	a->mode=DECODER_FIXTURE_BAD_OUTPUT;
	REQUIRE(images->get_image(images,handle,1,&input)==EFI_INVALID_PARAMETER&&a->decodes==4&&!b->decodes);
	a->mode=DECODER_FIXTURE_REMOVE;
	REQUIRE(images->get_image(images,handle,1,&input)==EFI_MEDIA_CHANGED&&a->decodes==5&&!b->decodes);
	REQUIRE(boot->unload_image(a->driver)==EFI_SUCCESS&&a->unloads==1&&!a->failed);
	REQUIRE(images->get_image(images,handle,1,&input)==EFI_SUCCESS&&b->decodes==1&&!b->failed);
	REQUIRE(boot->unload_image(b->driver)==EFI_SUCCESS&&b->unloads==1);
	REQUIRE(images->get_image(images,handle,1,&input)==EFI_UNSUPPORTED);
	REQUIRE(boot->free_pool(a)==EFI_SUCCESS&&boot->free_pool(b)==EFI_SUCCESS&&database->remove_package_list(database,handle)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID,ex_guid=EFI_HII_IMAGE_EX_PROTOCOL_GUID;
	static const efi_guid decoder_guid=EFI_HII_IMAGE_DECODER_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS&&database);
	REQUIRE(boot->locate_proto(&ex_guid,NULL,(void**)&images)==EFI_SUCCESS&&images);
	REQUIRE(boot->locate_proto(&decoder_guid,NULL,(void**)&decoder)==EFI_SUCCESS&&decoder);
	REQUIRE(decoder_test()==EFI_SUCCESS&&image_ex_test()==EFI_SUCCESS&&external_test(image)==EFI_SUCCESS);
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI ImageEx and decoder probe passed\r\n");
	return EFI_SUCCESS;
}

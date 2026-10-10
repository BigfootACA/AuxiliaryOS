/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/hii_database.h>
#include<efi/protocols/hii_image.h>
#include<efi/protocols/hii_package_list.h>
#include<limits.h>
#include"image-codec-data.h"

static efi_system_table*system_table;
static efi_boot_services*boot;
static efi_hii_database_protocol*database;
static efi_hii_image_protocol*images;
static efi_hii_handle handle;
static efi_graphics_output_protocol*gop;
static efi_graphics_output_protocol_blt original_blt;
static unsigned reads,writes,notifications;
static bool callback_failed;
static const efi_guid list_guid={0x3c77581a,0xa8c1,0x4f2b,{0x82,0x1d,0x0d,0xfa,0x3e,0x45,0x5a,0x62}};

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
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"EFI HII image failure line ");
	(void)system_table->con_stdout->output_string(system_table->con_stdout,number+at+1);
	(void)system_table->con_stdout->output_string(system_table->con_stdout,L"\r\n");
	return EFI_ABORTED;
}

#define REQUIRE(_condition) do{if(!(_condition))return failure(__LINE__);}while(0)

static bool pixel_equal(const efi_graphics_output_blt_pixel*a,const efi_graphics_output_blt_pixel*b){
	return a->blue==b->blue&&a->green==b->green&&a->red==b->red;
}

static efi_status efiapi package_notify(
	uint8_t type,const efi_guid*guid,const efi_hii_package_header*package,efi_hii_handle record,efi_hii_database_notify_type action
){
	notifications++;
	if(type!=EFI_HII_PACKAGE_IMAGES||guid||!package||record!=handle||action!=EFI_HII_DATABASE_NOTIFY_NEW_PACK)callback_failed=true;
	efi_image_input readback;
	if(images->get_image(images,record,1,&readback)!=EFI_SUCCESS||readback.width!=4||readback.height!=3)callback_failed=true;
	return EFI_SUCCESS;
}

static efi_status efiapi blt_hook(
	efi_graphics_output_protocol*protocol,efi_graphics_output_blt_pixel*buffer,efi_graphics_output_blt_operation operation,
	uintn_t sx,uintn_t sy,uintn_t dx,uintn_t dy,uintn_t width,uintn_t height,uintn_t delta
){
#ifdef EFI_HII_GOP_FAULT
	*(volatile uint64_t*)0=1;
#endif
	if(protocol!=gop||width!=4||height!=3||delta!=width*sizeof(*buffer))callback_failed=true;
	if(operation==efi_blt_video_to_blt_buffer)reads++;
	else if(operation==efi_blt_buffer_to_video)writes++;
	else callback_failed=true;
	void*pool=NULL;
	if(boot->alloc_pool(efi_bs_data,24,&pool)!=EFI_SUCCESS||boot->free_pool(pool)!=EFI_SUCCESS)callback_failed=true;
	return original_blt(protocol,buffer,operation,sx,sy,dx,dy,width,height,delta);
}

static efi_status bitmap_draw(const efi_image_input*image){
	efi_image_output*allocated=NULL;
	REQUIRE(images->draw_image(images,EFI_HII_DRAW_FLAG_FORCE_OPAQUE,image,&allocated,1,2)==EFI_SUCCESS&&allocated);
	REQUIRE(allocated->width==5&&allocated->height==5);
	REQUIRE(pixel_equal(allocated->image.bitmap+11,image->bitmap)&&!allocated->image.bitmap[0].red);
	REQUIRE(boot->free_pool(allocated->image.bitmap)==EFI_SUCCESS&&boot->free_pool(allocated)==EFI_SUCCESS);
	allocated=NULL;
	REQUIRE(images->draw_image(images,EFI_HII_DRAW_FLAG_FORCE_TRANS,image,&allocated,0,0)==EFI_INVALID_PARAMETER&&!allocated);
	REQUIRE(images->draw_image(images,EFI_HII_DRAW_FLAG_CLIP,image,&allocated,0,0)==EFI_INVALID_PARAMETER&&!allocated);
	REQUIRE(images->draw_image(images,EFI_HII_DRAW_FLAG_TRANSPARENT,image,&allocated,0,0)==EFI_INVALID_PARAMETER&&!allocated);
	efi_graphics_output_blt_pixel pixels[6];
	efi_graphics_output_blt_pixel background={.blue=7,.green=8,.red=9};
	for(unsigned i=0;i<ARRAY_SIZE(pixels);i++)pixels[i]=background;
	efi_image_output output={.width=3,.height=2,.image={.bitmap=pixels}};
	efi_image_output*target=&output;
	REQUIRE(images->draw_image(images,EFI_HII_DRAW_FLAG_FORCE_TRANS,image,&target,1,0)==EFI_SUCCESS);
	REQUIRE(pixel_equal(pixels,&background)&&pixel_equal(pixels+1,image->bitmap)&&pixel_equal(pixels+2,&background));
	REQUIRE(images->draw_image_id(images,EFI_HII_DRAW_FLAG_FORCE_OPAQUE,handle,1,&target,1,0)==EFI_SUCCESS&&!pixels[2].red);
	REQUIRE(images->draw_image(images,0,image,&target,3,0)==EFI_INVALID_PARAMETER);
	REQUIRE(images->draw_image(images,0,image,NULL,0,0)==EFI_INVALID_PARAMETER);
	return EFI_SUCCESS;
}

static efi_status compressed(void){
	uint8_t bytes[512];
	efi_hii_package_list_header list={.guid=list_guid};
	efi_hii_image_package_hdr package={
		.header={.type=EFI_HII_PACKAGE_IMAGES},
		.image_info_offset=sizeof(package),
	};
	size_t at=sizeof(list)+sizeof(package);
	bytes[at++]=EFI_HII_IIBT_IMAGE_PNG;
	uint32_t length=sizeof(image_fixture_png);
	memcpy(bytes+at,&length,sizeof(length));
	at+=sizeof(length);
	memcpy(bytes+at,image_fixture_png,length);
	at+=length;
	bytes[at++]=EFI_HII_IIBT_IMAGE_JPEG;
	length=sizeof(image_fixture_jpeg);
	memcpy(bytes+at,&length,sizeof(length));
	at+=sizeof(length);
	memcpy(bytes+at,image_fixture_jpeg,length);
	at+=length;
	bytes[at++]=EFI_HII_IIBT_END;
	package.header.length=at-sizeof(list);
	uint32_t end=(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(end);
	memcpy(bytes+at,&end,sizeof(end));
	at+=sizeof(end);
	list.length=at;
	memcpy(bytes,&list,sizeof(list));
	memcpy(bytes+sizeof(list),&package,sizeof(package));
	efi_hii_handle record=NULL;
	REQUIRE(database->new_package_list(database,(void*)bytes,NULL,&record)==EFI_SUCCESS);
	efi_image_input decoded;
	REQUIRE(images->get_image(images,record,1,&decoded)==EFI_SUCCESS&&decoded.width==2&&decoded.height==2);
	REQUIRE(decoded.bitmap[0].red==17&&decoded.bitmap[0].green==201&&decoded.bitmap[0].blue==83);
	REQUIRE(images->get_image(images,record,2,&decoded)==EFI_SUCCESS&&decoded.width==2&&decoded.height==2);
	REQUIRE(decoded.bitmap[0].red>=15&&decoded.bitmap[0].red<=19&&decoded.bitmap[0].green>=199&&decoded.bitmap[0].blue>=81);
	REQUIRE(database->remove_package_list(database,record)==EFI_SUCCESS);
	return EFI_SUCCESS;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services)return EFI_LOAD_ERROR;
	system_table=system;
	boot=system->boot_services;
	static const efi_guid database_guid=EFI_HII_DATABASE_PROTOCOL_GUID,images_guid=EFI_HII_IMAGE_PROTOCOL_GUID;
	static const efi_guid gop_guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
	REQUIRE(boot->locate_proto(&database_guid,NULL,(void**)&database)==EFI_SUCCESS&&database);
	REQUIRE(boot->locate_proto(&images_guid,NULL,(void**)&images)==EFI_SUCCESS&&images);
	struct{
		efi_hii_package_list_header header;
		uint32_t end;
	}__attribute__((packed)) list={
		{list_guid,sizeof(list)},(uint32_t)EFI_HII_PACKAGE_END<<EFI_HII_PACKAGE_TYPE_SHIFT|sizeof(uint32_t),
	};
	REQUIRE(database->new_package_list(database,&list.header,image,&handle)==EFI_SUCCESS);
	efi_handle notification=NULL;
	efi_status status=database->register_package_notify(
		database,EFI_HII_PACKAGE_IMAGES,NULL,package_notify,EFI_HII_DATABASE_NOTIFY_NEW_PACK,&notification
	);
	REQUIRE(status==EFI_SUCCESS);
	efi_graphics_output_blt_pixel pixels[12];
	for(unsigned i=0;i<ARRAY_SIZE(pixels);i++)pixels[i]=(efi_graphics_output_blt_pixel){.blue=i+1,.green=i+31,.red=i+71};
	pixels[1]=(efi_graphics_output_blt_pixel){0};
	efi_image_input source={EFI_IMAGE_TRANSPARENT,4,3,pixels},snapshot,second;
	struct{
		efi_image_id id;
		uint8_t guard[6];
	}output={0,{1,2,3,4,5,6}};
	REQUIRE(images->new_image(images,handle,&output.id,&source)==EFI_SUCCESS&&output.id==1&&notifications==1&&!callback_failed);
	REQUIRE(output.guard[0]==1&&output.guard[5]==6);
	REQUIRE(database->unregister_package_notify(database,notification)==EFI_SUCCESS);
	REQUIRE(images->get_image(images,handle,1,&snapshot)==EFI_SUCCESS&&snapshot.width==4&&snapshot.height==3);
	REQUIRE(pixel_equal(snapshot.bitmap,pixels)&&snapshot.flags==EFI_IMAGE_TRANSPARENT);
#ifdef EFI_HII_IMAGE_FAULT
	((volatile uint8_t*)snapshot.bitmap)[0]=0;
	return EFI_COMPROMISED_DATA;
#endif
	REQUIRE(boot->free_pool(snapshot.bitmap)==EFI_INVALID_PARAMETER&&boot->free_pages((efi_address){.ptr=snapshot.bitmap},1)==EFI_NOT_FOUND);
	REQUIRE(images->get_image(images,handle,1,&second)==EFI_SUCCESS&&second.bitmap==snapshot.bitmap);
	REQUIRE(images->get_image(images,handle,0,&second)==EFI_INVALID_PARAMETER);
	REQUIRE(images->get_image(images,handle,99,&second)==EFI_NOT_FOUND);
	REQUIRE(images->new_image(images,handle,NULL,&source)==EFI_INVALID_PARAMETER);
	REQUIRE(images->set_image(images,handle,1,NULL)==EFI_INVALID_PARAMETER);
	REQUIRE(bitmap_draw(&source)==EFI_SUCCESS);
	REQUIRE(boot->locate_proto(&gop_guid,NULL,(void**)&gop)==EFI_SUCCESS&&gop);
	efi_graphics_output_blt_pixel background={.blue=41,.green=51,.red=61};
	REQUIRE(gop->blt(gop,&background,efi_blt_video_fill,0,0,10,20,4,3,0)==EFI_SUCCESS);
	efi_image_output screen={.width=gop->mode->info->width,.height=gop->mode->info->height,.image={.screen=gop}};
	efi_image_output*target=&screen;
	original_blt=gop->blt;
	gop->blt=blt_hook;
	status=images->draw_image(images,EFI_HII_DIRECT_TO_SCREEN,&source,&target,10,20);
	gop->blt=original_blt;
	REQUIRE(status==EFI_SUCCESS&&reads==1&&writes==1&&!callback_failed);
	efi_graphics_output_blt_pixel readback[12];
	REQUIRE(gop->blt(gop,readback,efi_blt_video_to_blt_buffer,10,20,0,0,4,3,0)==EFI_SUCCESS);
	REQUIRE(pixel_equal(readback,pixels)&&pixel_equal(readback+1,&background));
	pixels[0].red=199;
	REQUIRE(images->set_image(images,handle,1,&source)==EFI_SUCCESS);
	REQUIRE(snapshot.bitmap[0].red==71&&images->get_image(images,handle,1,&second)==EFI_SUCCESS&&second.bitmap!=snapshot.bitmap&&second.bitmap[0].red==199);
	uintn_t size=0;
	REQUIRE(database->export_package_lists(database,handle,&size,NULL)==EFI_BUFFER_TOO_SMALL);
	void*exported=NULL;
	REQUIRE(boot->alloc_pool(efi_bs_data,size,&exported)==EFI_SUCCESS&&database->export_package_lists(database,handle,&size,exported)==EFI_SUCCESS);
	REQUIRE(database->remove_package_list(database,handle)==EFI_SUCCESS);
	REQUIRE(images->get_image(images,handle,1,&second)==EFI_NOT_FOUND);
	REQUIRE(database->new_package_list(database,exported,image,&handle)==EFI_SUCCESS&&images->get_image(images,handle,1,&second)==EFI_SUCCESS);
	REQUIRE(second.bitmap[0].red==199&&snapshot.bitmap[0].red==71);
	REQUIRE(boot->free_pool(exported)==EFI_SUCCESS&&database->remove_package_list(database,handle)==EFI_SUCCESS);
	REQUIRE(compressed()==EFI_SUCCESS);
	(void)system->con_stdout->output_string(system->con_stdout,L"EFI HII image probe passed\r\n");
	return EFI_SUCCESS;
}

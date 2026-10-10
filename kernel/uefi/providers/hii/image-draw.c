/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-private.h"

typedef enum image_draw_phase{
	IMAGE_DRAW_READ_SCREEN,
	IMAGE_DRAW_WRITE_SCREEN,
}image_draw_phase;

typedef struct image_draw_call{
	efi_memory_region*region;
	efi_image_record*provider;
	efi_graphics_output_blt_pixel*source;
	uint8_t*coverage;
	efi_status(*result)(efi_domain*,void*,efi_status);
	void*result_data;
	bool completed;
	uintn_t screen;
	uintn_t function;
	uintn_t x;
	uintn_t y;
	size_t width;
	size_t height;
	image_draw_phase phase;
}image_draw_call;

static bool off(const efi_graphics_output_blt_pixel*pixel){
	return !pixel->red&&!pixel->green&&!pixel->blue;
}

static void draw_release(efi_domain*domain,void*state,void*data){
	(void)state;
	image_draw_call*draw=data;
	if(draw->region)(void)efi_domain_release_region(domain,draw->region);
	efi_image_call_put(draw->provider);
	free(draw->source);
	free(draw->coverage);
	if(draw->result&&!draw->completed)draw->result(domain,draw->result_data,EFI_ABORTED);
	free(draw);
}

static efi_status draw_call(efi_provider_call*call,image_draw_call*draw){
	uintn_t source_x=0,source_y=0,destination_x=draw->x,destination_y=draw->y;
	efi_graphics_output_blt_operation operation=efi_blt_buffer_to_video;
	if(draw->phase==IMAGE_DRAW_READ_SCREEN){
		source_x=draw->x;
		source_y=draw->y;
		destination_x=destination_y=0;
		operation=efi_blt_video_to_blt_buffer;
	}
	uintn_t args[]={
		draw->screen,mm_pinned_phys(draw->region->memory),operation,source_x,source_y,destination_x,destination_y,
		draw->width,draw->height,draw->width*sizeof(efi_graphics_output_blt_pixel),
	};
	return efi_provider_call_upcall(call,draw->provider,draw->function,args,ARRAY_SIZE(args));
}

static efi_status draw_resume(efi_provider_call*call,void*state,void*data,efi_status status){
	efi_hii_database*database=state;
	image_draw_call*draw=data;
	if(status!=EFI_SUCCESS||draw->phase==IMAGE_DRAW_WRITE_SCREEN){
		draw->completed=true;
		if(draw->result)status=draw->result(database->domain,draw->result_data,status);
		return status;
	}
	efi_graphics_output_blt_pixel*destination=mm_pinned_data(draw->region->memory);
	for(size_t i=0;i<draw->width*draw->height;i++)if(draw->coverage?draw->coverage[i]:!off(draw->source+i))destination[i]=draw->source[i];
	draw->phase=IMAGE_DRAW_WRITE_SCREEN;
	status=draw_call(call,draw);
	if(status!=EFI_SUCCESS){
		draw->completed=true;
		if(draw->result)status=draw->result(database->domain,draw->result_data,status);
	}
	return status;
}

static const efi_provider_continuation_ops draw_ops={.resume=draw_resume,.release=draw_release};

static efi_status draw_screen(
	efi_provider_call*call,efi_hii_database*state,const efi_image_input*image,const efi_image_output*output,
	uintn_t x,uintn_t y,size_t width,size_t height,bool transparent,const uint8_t*coverage,
	efi_status(*result)(efi_domain*,void*,efi_status),void*result_data,bool*transferred
){
	uintn_t address=(uintn_t)output->image.screen;
	efi_graphics_output_protocol protocol;
	if(mm_copy_from_user(state->domain->mm,&protocol,address,sizeof(protocol)))return EFI_INVALID_PARAMETER;
	if(!efi_guest_address_valid(state->domain->mm,(uintn_t)protocol.blt))return EFI_INVALID_PARAMETER;
	image_draw_call*draw=zalloc(sizeof(*draw));
	if(!draw)return EFI_OUT_OF_RESOURCES;
	draw->screen=address;
	draw->function=(uintn_t)protocol.blt;
	draw->width=width;
	draw->height=height;
	draw->x=x;
	draw->y=y;
	draw->phase=transparent?IMAGE_DRAW_READ_SCREEN:IMAGE_DRAW_WRITE_SCREEN;
	efi_image_record*record=efi_provider_call_image_get(call,draw->function);
	draw->provider=efi_image_callback_pin(record);
	efi_image_unref(record);
	efi_status status=EFI_ACCESS_DENIED;
	if(!draw->provider)goto fail;
	size_t bytes=width*height*sizeof(*image->bitmap);
	status=efi_domain_allocate_region(state->domain,efi_bs_data,bytes,VM_READ|VM_WRITE,&draw->region);
	if(status!=EFI_SUCCESS)goto fail;
	if(transparent){
		draw->source=malloc(bytes);
		if(!draw->source){
			status=EFI_OUT_OF_RESOURCES;
			goto fail;
		}
		if(coverage){
			draw->coverage=malloc(width*height);
			if(!draw->coverage){
				status=EFI_OUT_OF_RESOURCES;
				goto fail;
			}
			for(size_t row=0;row<height;row++)memcpy(draw->coverage+row*width,coverage+row*image->width,width);
		}
	}
	efi_graphics_output_blt_pixel*copy=draw->source?:mm_pinned_data(draw->region->memory);
	for(size_t row=0;row<height;row++)memcpy(copy+row*width,image->bitmap+row*image->width,width*sizeof(*copy));
	status=efi_provider_call_bind(call,&draw_ops,draw);
	if(status!=EFI_SUCCESS)goto fail;
	draw->result=result;
	draw->result_data=result_data;
	if(transferred)*transferred=true;
	return draw_call(call,draw);
fail:
	draw_release(state->domain,state,draw);
	return status;
}

static efi_status draw_allocated(efi_hii_database*state,const efi_image_input*image,uintn_t output,uintn_t x,uintn_t y){
	if(x>UINT16_MAX-image->width||y>UINT16_MAX-image->height)return EFI_INVALID_PARAMETER;
	efi_image_output result={.width=image->width+x,.height=image->height+y};
	size_t pixels=(size_t)result.width*result.height;
	if(pixels>EFI_HII_IMAGE_PIXEL_LIMIT)return EFI_OUT_OF_RESOURCES;
	uintn_t bitmap=0,metadata=0;
	efi_status status=efi_domain_allocate_pool(state->domain,efi_bs_data,pixels*sizeof(*image->bitmap),&bitmap);
	if(status!=EFI_SUCCESS)return status;
	status=efi_domain_allocate_pool(state->domain,efi_bs_data,sizeof(result),&metadata);
	if(status!=EFI_SUCCESS)goto fail;
	result.image.bitmap=(void*)bitmap;
	for(size_t row=0;row<image->height;row++){
		uintn_t destination=bitmap+((row+y)*result.width+x)*sizeof(*image->bitmap);
		if(mm_copy_to_user(state->domain->mm,destination,image->bitmap+row*image->width,image->width*sizeof(*image->bitmap))){
			status=EFI_INVALID_PARAMETER;
			goto fail;
		}
	}
	if(mm_copy_to_user(state->domain->mm,metadata,&result,sizeof(result))||mm_copy_to_user(state->domain->mm,output,&metadata,sizeof(metadata))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	return EFI_SUCCESS;
fail:
	if(metadata)(void)efi_domain_free_pool(state->domain,metadata);
	(void)efi_domain_free_pool(state->domain,bitmap);
	return status;
}

efi_status efi_hii_image_draw_masked(
	efi_provider_call*call,efi_hii_database*state,const efi_image_input*image,const uint8_t*coverage,uint32_t flags,
	uintn_t output,uintn_t x,uintn_t y,efi_status(*result)(efi_domain*,void*,efi_status),void*result_data,bool*transferred
){
	if(transferred)*transferred=false;
	uint32_t valid=EFI_HII_DRAW_FLAG_CLIP|EFI_HII_DRAW_FLAG_TRANSPARENT|EFI_HII_DIRECT_TO_SCREEN;
	if(flags&~valid||(flags&EFI_HII_DRAW_FLAG_TRANSPARENT)==EFI_HII_DRAW_FLAG_TRANSPARENT)return EFI_INVALID_PARAMETER;
	if(!efi_hii_output(state,output,sizeof(uintn_t)))return EFI_INVALID_PARAMETER;
	uintn_t address=0;
	if(mm_copy_from_user(state->domain->mm,&address,output,sizeof(address)))return EFI_INVALID_PARAMETER;
	bool transparent=(image->flags&EFI_IMAGE_TRANSPARENT)!=0;
	if(flags&EFI_HII_DRAW_FLAG_FORCE_TRANS)transparent=true;
	if(flags&EFI_HII_DRAW_FLAG_FORCE_OPAQUE)transparent=false;
	if(!address){
		if(transparent||(flags&(EFI_HII_DRAW_FLAG_CLIP|EFI_HII_DIRECT_TO_SCREEN)))return EFI_INVALID_PARAMETER;
		return draw_allocated(state,image,output,x,y);
	}
	efi_image_output destination;
	if(mm_copy_from_user(state->domain->mm,&destination,address,sizeof(destination)))return EFI_INVALID_PARAMETER;
	if(!destination.width||!destination.height||x>=destination.width||y>=destination.height)return EFI_INVALID_PARAMETER;
	size_t width=MIN(image->width,destination.width-x),height=MIN(image->height,destination.height-y);
	if(flags&EFI_HII_DIRECT_TO_SCREEN)return draw_screen(call,state,image,&destination,x,y,width,height,transparent,coverage,result,result_data,transferred);
	uintn_t bitmap=(uintn_t)destination.image.bitmap;
	uint32_t permissions=VM_WRITE|(transparent?VM_READ:0);
	for(size_t row=0;row<height;row++){
		uintn_t target=bitmap+((row+y)*destination.width+x)*sizeof(*image->bitmap);
		if(target<bitmap||!efi_provider_user_range(state->domain->mm,target,width*sizeof(*image->bitmap),permissions))return EFI_INVALID_PARAMETER;
	}
	efi_graphics_output_blt_pixel*buffer=malloc(width*sizeof(*buffer));
	if(!buffer)return EFI_OUT_OF_RESOURCES;
	efi_status status=EFI_SUCCESS;
	for(size_t row=0;row<height;row++){
		uintn_t target=bitmap+((row+y)*destination.width+x)*sizeof(*buffer);
		if(transparent&&mm_copy_from_user(state->domain->mm,buffer,target,width*sizeof(*buffer))){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		for(size_t column=0;column<width;column++){
			const efi_graphics_output_blt_pixel*source=image->bitmap+row*image->width+column;
			bool visible=coverage?coverage[row*image->width+column]:!off(source);
			if(!transparent||visible)buffer[column]=*source;
		}
		if(mm_copy_to_user(state->domain->mm,target,buffer,width*sizeof(*buffer))){
			status=EFI_INVALID_PARAMETER;
			break;
		}
	}
	free(buffer);
	return status;
}

efi_status efi_hii_image_draw(
	efi_provider_call*call,efi_hii_database*state,const efi_image_input*image,uint32_t flags,uintn_t output,uintn_t x,uintn_t y
){
	return efi_hii_image_draw_masked(call,state,image,NULL,flags,output,x,y,NULL,NULL,NULL);
}

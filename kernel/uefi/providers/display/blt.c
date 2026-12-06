/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"display-private.h"

static bool rectangle(screen*screen,uint64_t x,uint64_t y,uint64_t width,uint64_t height){
	return width&&height&&x<screen->width&&y<screen->height&&width<=screen->width-x&&height<=screen->height-y;
}

static bool buffer_range(mm_struct*mm,uintn_t buffer,size_t x,size_t y,size_t width,size_t height,size_t delta,bool write){
	if(!buffer||!width||!height||width>SIZE_MAX/4||x>SIZE_MAX/4-width)return false;
	size_t row=(x+width)*4;
	if(delta<row||y>SIZE_MAX-height||(y+height-1)>SIZE_MAX/delta)return false;
	size_t end=(y+height-1)*delta;
	if(end>SIZE_MAX-row||buffer>UINTN_MAX-end-row)return false;
	for(size_t i=0;i<height;i++)if(!efi_provider_user_range(mm,buffer+(y+i)*delta+x*4,width*4,write?VM_WRITE:VM_READ))return false;
	return true;
}

efi_status efi_display_blt(efi_display_state*state,efi_display_device*device,const uint64_t*args){
	if(args[2]>=efi_graphics_output_blt_operation_max||!args[7]||!args[8])return EFI_INVALID_PARAMETER;
	if(!device->region||!device->surface)return EFI_NOT_STARTED;
	screen*screen=&device->pixels;
	uintn_t buffer=args[1];
	uint64_t sx=args[3],sy=args[4],dx=args[5],dy=args[6],width=args[7],height=args[8];
	efi_graphics_output_blt_operation operation=(efi_graphics_output_blt_operation)args[2];
	if(operation!=efi_blt_buffer_to_video&&operation!=efi_blt_video_fill&&!rectangle(screen,sx,sy,width,height))return EFI_INVALID_PARAMETER;
	if(operation!=efi_blt_video_to_blt_buffer&&!rectangle(screen,dx,dy,width,height))return EFI_INVALID_PARAMETER;
	if(width>SIZE_MAX/4||height>SIZE_MAX/(width*4))return EFI_INVALID_PARAMETER;
	size_t delta=args[9]?:width*4,bytes=width*height*4;
	if(!args[9]&&operation==efi_blt_buffer_to_video&&(sx||sy))return EFI_INVALID_PARAMETER;
	if(!args[9]&&operation==efi_blt_video_to_blt_buffer&&(dx||dy))return EFI_INVALID_PARAMETER;
	if(operation==efi_blt_buffer_to_video&&!buffer_range(state->domain->mm,buffer,sx,sy,width,height,delta,false))return EFI_INVALID_PARAMETER;
	if(operation==efi_blt_video_to_blt_buffer&&!buffer_range(state->domain->mm,buffer,dx,dy,width,height,delta,true))return EFI_INVALID_PARAMETER;
	efi_graphics_output_blt_pixel fill={0};
	if(operation==efi_blt_video_fill&&mm_copy_from_user(state->domain->mm,&fill,buffer,sizeof(fill)))return EFI_INVALID_PARAMETER;
	uint8_t*bounce=NULL;
	if(operation==efi_blt_buffer_to_video||operation==efi_blt_video_to_blt_buffer){
		if(!(bounce=malloc(bytes)))return EFI_OUT_OF_RESOURCES;
	}
	efi_status status=EFI_SUCCESS;
	if(operation==efi_blt_buffer_to_video){
		for(size_t y=0;y<height;y++)if(mm_copy_from_user(state->domain->mm,bounce+y*width*4,buffer+(sy+y)*delta+sx*4,width*4)){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	if(operation==efi_blt_video_fill){
		area dest={{dx,dy},{dx+width,dy+height}};
		color color={.blue=fill.blue,.green=fill.green,.red=fill.red};
		if(screen_fill_block(screen,&dest,color))status=EFI_DEVICE_ERROR;
	}else if(operation==efi_blt_video_to_video){
		area src={{sx,sy},{sx+width,sy+height}},dest={{dx,dy},{dx+width,dy+height}};
		if(screen_move_block(screen,&src,&dest))status=EFI_DEVICE_ERROR;
	}else{
		uintn_t flags=spinlock_lock_irqsave(&screen->lock);
		for(size_t y=0;y<height;y++){
			if(operation==efi_blt_buffer_to_video)
				memcpy((uint8_t*)screen->buffer+(dy+y)*screen->stride+dx*4,bounce+y*width*4,width*4);
			else memcpy(bounce+y*width*4,(uint8_t*)screen->buffer+(sy+y)*screen->stride+sx*4,width*4);
		}
		spinlock_unlock_irqrestore(&screen->lock,flags);
		if(operation==efi_blt_video_to_blt_buffer){
			for(size_t y=0;y<height;y++)if(mm_copy_to_user(state->domain->mm,buffer+(dy+y)*delta+dx*4,bounce+y*width*4,width*4)){
				status=EFI_INVALID_PARAMETER;
				break;
			}
		}
	}
	if(status==EFI_SUCCESS&&operation!=efi_blt_video_to_blt_buffer){
		area dirty={{dx,dy},{dx+width,dy+height}};
		uint64_t deadline=efi_display_busy_deadline();
		int r;
		do{
			r=display_endpoint_mode_set(device->endpoint,device->current);
			if(!r)r=display_surface_activate(device->surface);
			if(!r)r=display_surface_refresh(device->surface,&dirty);
		}while(efi_display_busy_retry(r,deadline));
		if(r)status=EFI_DEVICE_ERROR;
	}
done:
	free(bounce);
	return status;
}

//
// Created by bigfoot on 2023/11/3.
//

#define TAG "uefi-display"
#include"uefi_loader.h"
#include<efi/protocols/graphics_output.h>
#include<kernel/cmdline.h>
#include<kernel/video/color.h>
#include<kernel/driver/display.h>

extern boot_screen efi_screen;
struct args{
	efi_boot_services*bs;
	uint32_t w,h;
};

static bool try_gop_mode(
	struct args*a,uint32_t i,
	efi_graphics_output_protocol*gop,
	efi_graphics_output_mode_information*info
){
	efi_status s;
	boot_screen scr;
	memzero(&scr,sizeof(boot_screen));
	scr.phys_base=gop->mode->fb_base.uintn;
	scr.phys_len=gop->mode->fb_size;
	if(a->w!=0&&info->width!=a->w)return false;
	if(a->h!=0&&info->height!=a->h)return false;
	scr.width=info->width,scr.height=info->height;
	switch(info->format){
		case PIXEL_RGBA8888:scr.format=FORMAT_RGBA8888;break;
		case PIXEL_BGRA8888:scr.format=FORMAT_BGRA8888;break;
		default:r_log_warn(false,"skip gop mode %"FMT_U32" because unsupported pixel format",i);
	}
	scr.stride=info->scan*color_format_bits(scr.format)/8;
	if(i!=gop->mode->mode){
		s=gop->set_mode(gop,i);
		if(efi_error(s))r_log_warn(
			false,"skip gop mode %"FMT_U32" because set mode failed: %s",
			i,efi_status_to_string(s)
		);
	}
	memcpy(&efi_screen,&scr,sizeof(boot_screen));
	r_log_info(true,
		"found Graphics Output mode %"FMT_U32
		" display %"FMT_U32"x%"FMT_U32
		" at 0x%"FMT_HN" as efi framebuffer",
		i,info->width,info->height,
		gop->mode->fb_base.uintn
	);
}
static bool try_gop(struct args*a,efi_handle hand){
	uint32_t i;
	efi_status s;
	uintn_t size;
	efi_graphics_output_protocol*gop=NULL;
	efi_graphics_output_mode_information*info=NULL;
	s=a->bs->handle_proto(hand,&gEfiGraphicsOutputProtocolGuid,(void**)&gop);
	if(efi_error(s)||!gop)r_log_warn(
		false,"locate graphics output protocol failed: %s",
		efi_status_to_string(s)
	);
	if(unlikely(!gop->mode||!gop->mode->info))gop->set_mode(gop,0);
	if(unlikely(!gop->mode))r_log_warn(false,"skip gop %p because no mode",gop);
	if(unlikely(!gop->mode->fb_base.ptr||gop->mode->fb_size<=0))
		r_log_warn(false,"skip gop %p because no framebuffer",gop);
	for(i=0;i<gop->mode->max_mode;i++,info=NULL){
		size=sizeof(efi_graphics_output_mode_information);
		s=gop->query_mode(gop,i,&size,&info);
		if(efi_error(s)||!info)continue;
		if(try_gop_mode(a,i,gop,info))return true;
	}
	return false;
}

static bool try_protocol(
	struct args*a,const guid*guid,
	bool(*func)(struct args*,efi_handle)
){
	efi_status s;
	uintn_t cnt=0,i;
	efi_handle*hands=NULL;
	s=a->bs->locate_handle_buffer(
		search_by_protocol,guid,NULL,&cnt,&hands
	);
	if(s==EFI_NOT_FOUND)return false;
	if(efi_error(s))r_log_warn(
		false,"locate handles failed: %s",
		efi_status_to_string(s)
	);
	for(i=0;i<cnt;i++){
		if(unlikely(!hands[i]))continue;
		if(func(a,hands[i]))return true;
	}
	a->bs->free_pool(hands);
	return false;
}

static bool parse_mode(struct args*a,const char*mode){
	unsigned long num;
	char buff[128],*p,*end;
	if(unlikely(!a||!mode||!*mode))return false;
	if(unlikely(!(p=strchr(mode,'x'))))
		r_log_warn(false,"bad mode: %s",mode);
	size_t len=p-mode+1;
	memzero(buff,sizeof(buff));
	strncpy(buff,mode,MIN(sizeof(buff),len)-1);
	errno=0,end=NULL,num=strtoul(buff,&end,0);
	if(unlikely(errno!=0||end==buff||*end))
		r_log_warn(false,"bad mode width: %s",mode);
	strncpy(buff,p+1,sizeof(buff)-len-2);
	a->w=num,errno=0,end=NULL,num=strtoul(buff,&end,0);
	if(unlikely(errno!=0||end==buff||*end))
		r_log_warn(false,"bad mode height: %s",mode);
	a->h=num;
	r_log_info(true,"use mode %"FMT_U32"x%"FMT_U32,a->w,a->h);
}

bool uefi_loader_find_efifb(efi_system_table*st){
	char buff[256];
	struct args a={NULL,0,0};
	if(unlikely(!(a.bs=st->boot_services)))return false;
	if(cmdline_get_value(buff,sizeof(buff),"mode"))parse_mode(&a,buff);
	if(try_protocol(&a,&gEfiGraphicsOutputProtocolGuid,try_gop))return true;
	if(a.w!=0||a.h!=0){
		log_warn(
			"could not find mode %"FMT_U32"x%"FMT_U32
			" in all devices, retry without mode",a.w,a.h
		);
		a.w=0,a.h=0;
		if(try_protocol(&a,&gEfiGraphicsOutputProtocolGuid,try_gop))return true;
	}
	r_log_warn(false,"no any display protocol found for efifb");
}

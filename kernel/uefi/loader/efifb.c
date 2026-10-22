//
// Created by bigfoot on 2023/11/3.
//

#define TAG "uefi-display"
#include"uefi_loader.h"
#include<efi/protocols/graphics_output.h>
#include<kernel/core/cmdline.h>
#include<kernel/video/color.h>
#include<kernel/video/bootlogo.h>
#include<kernel/interaction/display/display.h>

extern boot_screen efi_screen;
/* The output efi_screen describes, kept to draw the boot logo through. */
static efi_graphics_output_protocol*efifb_gop;
struct args{
	efi_boot_services*bs;
	uint32_t w;
	uint32_t h;
};

static bool gop_mode_format(
	const efi_graphics_output_mode_information*info,color_format*format
){
	if(unlikely(!info||!format))return false;
	switch(info->format){
		case PIXEL_RGBA8888:*format=FORMAT_RGBA8888;return true;
		case PIXEL_BGRA8888:*format=FORMAT_BGRA8888;return true;
		case PIXEL_BIT_MASK:
			if(info->mask.red_mask==0x000000ff&&info->mask.green_mask==0x0000ff00&&info->mask.blue_mask==0x00ff0000){
			 *format=FORMAT_RGBA8888;return true;
			}
			if(info->mask.red_mask==0x00ff0000&&info->mask.green_mask==0x0000ff00&&info->mask.blue_mask==0x000000ff){
			 *format=FORMAT_BGRA8888;return true;
			}
			return false;
		default:return false;
	}
}

static bool try_gop_mode(
	struct args*a,uint32_t i,
	efi_graphics_output_protocol*gop,
	efi_graphics_output_mode_information*info
){
	efi_status s;
	boot_screen scr;
	efi_graphics_output_mode_information*active;
	size_t bytes,required;
	if(unlikely(!a||!gop||!gop->mode||!info))return false;
	if(a->w!=0&&info->width!=a->w)return false;
	if(a->h!=0&&info->height!=a->h)return false;
	if(unlikely(!gop_mode_format(info,&scr.format)))
		r_log_warn(false,"skip gop mode %"FMT_U32" because unsupported pixel format",i);
	if(i!=gop->mode->mode){
		s=gop->set_mode(gop,i);
		if(efi_error(s))r_log_warn(
			false,"skip gop mode %"FMT_U32" because set mode failed: %s",
			i,efi_status_to_string(s)
			);
	}
	if(unlikely(!gop->mode||gop->mode->mode!=i||!(active=gop->mode->info)||!gop->mode->fb_base.ptr||!gop->mode->fb_size))
		r_log_warn(false,"skip gop mode %"FMT_U32" because framebuffer is unavailable",i);
	memzero(&scr,sizeof(scr));
	if(unlikely(!gop_mode_format(active,&scr.format)))
		r_log_warn(false,"skip gop mode %"FMT_U32" because active pixel format is unsupported",i);
	bytes=color_format_bits(scr.format)/8;
	if(unlikely(!bytes||!active->width||!active->height||active->scan<active->width))
		r_log_warn(false,"skip gop mode %"FMT_U32" because geometry is invalid",i);
	if(unlikely(active->scan>SIZE_MAX/bytes))
		r_log_warn(false,"skip gop mode %"FMT_U32" because stride overflows",i);
	scr.stride=(size_t)active->scan*bytes;
	if(unlikely(active->height>SIZE_MAX/scr.stride))
		r_log_warn(false,"skip gop mode %"FMT_U32" because size overflows",i);
	required=scr.stride*active->height;
	if(unlikely(required>gop->mode->fb_size))
		r_log_warn(false,"skip gop mode %"FMT_U32" because framebuffer is too small",i);
	scr.phys_base=gop->mode->fb_base.uintn;
	scr.phys_len=gop->mode->fb_size;
	scr.width=active->width,scr.height=active->height;
	memcpy(&efi_screen,&scr,sizeof(boot_screen));
	efifb_gop=gop;
	r_log_info(
		true,
		"found Graphics Output mode %"FMT_U32
		" display %"FMT_U32"x%"FMT_U32
		" at 0x%"FMT_HN" as efi framebuffer",
		i,scr.width,scr.height,scr.phys_base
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
	if(unlikely(!gop->mode||!gop->query_mode||!gop->set_mode))
		r_log_warn(false,"skip gop %p because mode operations are unavailable",gop);
	for(i=0;i<gop->mode->max_mode;i++,info=NULL){
		size=sizeof(efi_graphics_output_mode_information);
		s=gop->query_mode(gop,i,&size,&info);
		if(efi_error(s)||!info){
			if(info)a->bs->free_pool(info);
			continue;
		}
		bool found=try_gop_mode(a,i,gop,info);
		a->bs->free_pool(info);
		if(found)return true;
	}
	return false;
}

static bool try_protocol(
	struct args*a,const guid*guid,
	bool(*func)(struct args*,efi_handle)
){
	efi_status s;
	uintn_t cnt=0,i;
	bool found=false;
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
		if(func(a,hands[i])){
			found=true;
			break;
		}
	}
	if(hands)a->bs->free_pool(hands);
	return found;
}

static bool parse_mode(struct args*a,const char*mode){
	unsigned long num;
	size_t width_len,height_len;
	char buff[128],*p,*end;
	if(unlikely(!a||!mode||!*mode))return false;
	if(unlikely(!(p=strchr(mode,'x'))))
		r_log_warn(false,"bad mode: %s",mode);
	width_len=p-mode,height_len=strlen(p+1);
	if(unlikely(!width_len||width_len>=sizeof(buff)||!height_len||height_len>=sizeof(buff)))
		r_log_warn(false,"bad mode: %s",mode);
	memcpy(buff,mode,width_len),buff[width_len]=0;
	errno=0,end=NULL,num=strtoul(buff,&end,0);
	if(unlikely(errno!=0||end==buff||*end||!num||num>UINT32_MAX))
		r_log_warn(false,"bad mode width: %s",mode);
	a->w=(uint32_t)num;
	memcpy(buff,p+1,height_len),buff[height_len]=0;
	errno=0,end=NULL,num=strtoul(buff,&end,0);
	if(unlikely(errno!=0||end==buff||*end||!num||num>UINT32_MAX))
		r_log_warn(false,"bad mode height: %s",mode);
	a->h=(uint32_t)num;
	r_log_info(true,"use mode %"FMT_U32"x%"FMT_U32,a->w,a->h);
}

bool uefi_loader_find_efifb(efi_system_table*st){
	char buff[256];
	struct args a={NULL,0,0};
	if(unlikely(!st||!(a.bs=st->boot_services)))return false;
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

/* Any GOP will do for the logo, a Blt-only one too: those have no framebuffer for efifb. */
static efi_graphics_output_protocol*logo_gop(efi_boot_services*bs){
	efi_graphics_output_protocol*gop=NULL;
	if(efifb_gop)return efifb_gop;
	if(efi_error(bs->locate_proto(&gEfiGraphicsOutputProtocolGuid,NULL,(void**)&gop)))return NULL;
	return gop;
}

/*
 * The boot logo, black around it, drawn through GOP before the kernel starts;
 * the kernel draws it again in the same square. Firmware text would scroll
 * it away, so the console output keeps to warnings from here, as the
 * kernel's screen console does under the logo.
 */
void uefi_loader_draw_logo(efi_system_table*st){
	efi_graphics_output_blt_pixel black={0};
	efi_graphics_output_protocol*gop;
	uint32_t x,y,side,width,height;
	uint32_t*pixels;
	char value[16];
	efi_status s;
	int r;
	if(!st||!st->boot_services||!(gop=logo_gop(st->boot_services)))return;
	if(!gop->blt||!gop->mode||!gop->mode->info)return;
	if(cmdline_get_value(value,sizeof(value),"bootlogo")&&!strcmp(value,"0"))return;
	width=gop->mode->info->width,height=gop->mode->info->height;
	if(!width||!height)return;
	side=bootlogo_geometry(width,height,&x,&y);
	if(!(pixels=malloc((size_t)side*side*sizeof(*pixels))))return;
	if((r=bootlogo_render(pixels,side,side,BOOTLOGO_BACKGROUND))!=0){
		log_warn("cannot render the boot logo: %s",strerror(r));
		free(pixels);
		return;
	}
	s=gop->blt(gop,&black,efi_blt_video_fill,0,0,0,0,width,height,0);
	if(!efi_error(s))s=gop->blt(
		gop,(efi_graphics_output_blt_pixel*)pixels,efi_blt_buffer_to_video,
		0,0,x,y,side,side,(uintn_t)side*sizeof(*pixels)
	);
	free(pixels);
	if(efi_error(s)){
		log_warn("cannot draw the boot logo: %s",efi_status_to_string(s));
		return;
	}
	log_unregister_flush_cb_by_name("uefi-stdout");
	uefi_loader_output_register(st->con_stdout,"uefi-stdout",LOG_WARNING);
}

/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux framebuffer ABI conversion and ioctl handling.
 */

#define TAG "fbdev"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<linux/fb.h>
#include<kernel/mm/fault.h>
#include<kernel/video/color.h>
#include "fbdev.h"

_Static_assert(sizeof(struct fb_bitfield)==12,"Linux fb bitfield ABI");
_Static_assert(sizeof(struct fb_var_screeninfo)==160,"Linux fb variable ABI");
#if __SIZEOF_POINTER__ == 8
_Static_assert(sizeof(struct fb_fix_screeninfo)==80,"Linux fb fixed ABI");
#else
_Static_assert(sizeof(struct fb_fix_screeninfo)==68,"Linux fb fixed ABI");
#endif

static int fbdev_fill_bitfields(color_format format,struct fb_var_screeninfo*var){
#define FIELD(_member,_offset,_length) do{ \
	var->_member.offset=(_offset); \
	var->_member.length=(_length); \
}while(0)
	switch(format){
		case FORMAT_RGB565:
			FIELD(red,0,5);
			FIELD(green,5,6);
			FIELD(blue,11,5);
			break;
		case FORMAT_BGR565:
			FIELD(red,11,5);
			FIELD(green,5,6);
			FIELD(blue,0,5);
			break;
		case FORMAT_RGBA5551:
			FIELD(red,0,5);
			FIELD(green,5,5);
			FIELD(blue,10,5);
			FIELD(transp,15,1);
			break;
		case FORMAT_BGRA5551:
			FIELD(red,10,5);
			FIELD(green,5,5);
			FIELD(blue,0,5);
			FIELD(transp,15,1);
			break;
		case FORMAT_ARGB1555:
			FIELD(red,1,5);
			FIELD(green,6,5);
			FIELD(blue,11,5);
			FIELD(transp,0,1);
			break;
		case FORMAT_ABGR1555:
			FIELD(red,11,5);
			FIELD(green,6,5);
			FIELD(blue,1,5);
			FIELD(transp,0,1);
			break;
		case FORMAT_RGBA5658:
			FIELD(red,0,5);
			FIELD(green,5,6);
			FIELD(blue,11,5);
			FIELD(transp,16,8);
			break;
		case FORMAT_BGRA5658:
			FIELD(red,11,5);
			FIELD(green,5,6);
			FIELD(blue,0,5);
			FIELD(transp,16,8);
			break;
		case FORMAT_ARGB8565:
			FIELD(red,8,5);
			FIELD(green,13,6);
			FIELD(blue,19,5);
			FIELD(transp,0,8);
			break;
		case FORMAT_ABGR8565:
			FIELD(red,19,5);
			FIELD(green,13,6);
			FIELD(blue,8,5);
			FIELD(transp,0,8);
			break;
		case FORMAT_RGB888:
			FIELD(red,0,8);
			FIELD(green,8,8);
			FIELD(blue,16,8);
			break;
		case FORMAT_BGR888:
			FIELD(red,16,8);
			FIELD(green,8,8);
			FIELD(blue,0,8);
			break;
		case FORMAT_ARGB8888:
			FIELD(red,8,8);
			FIELD(green,16,8);
			FIELD(blue,24,8);
			FIELD(transp,0,8);
			break;
		case FORMAT_ABGR8888:
			FIELD(red,24,8);
			FIELD(green,16,8);
			FIELD(blue,8,8);
			FIELD(transp,0,8);
			break;
		case FORMAT_BGRA8888:
			FIELD(red,16,8);
			FIELD(green,8,8);
			FIELD(blue,0,8);
			FIELD(transp,24,8);
			break;
		case FORMAT_RGBA8888:
			FIELD(red,0,8);
			FIELD(green,8,8);
			FIELD(blue,16,8);
			FIELD(transp,24,8);
			break;
		case FORMAT_ARGB2101010:
			FIELD(red,2,10);
			FIELD(green,12,10);
			FIELD(blue,22,10);
			FIELD(transp,0,2);
			break;
		case FORMAT_ABGR2101010:
			FIELD(red,22,10);
			FIELD(green,12,10);
			FIELD(blue,2,10);
			FIELD(transp,0,2);
			break;
		case FORMAT_RGBA1010102:
			FIELD(red,0,10);
			FIELD(green,10,10);
			FIELD(blue,20,10);
			FIELD(transp,30,2);
			break;
		case FORMAT_BGRA1010102:
			FIELD(red,20,10);
			FIELD(green,10,10);
			FIELD(blue,0,10);
			FIELD(transp,30,2);
			break;
		default:RET(ENOTSUP);
	}
#undef FIELD
	return 0;
}

static int fbdev_fill_var(fbdev*fb,struct fb_var_screeninfo*var){
	size_t bits;
	if(unlikely(!fb||!var||fb->width>UINT32_MAX||fb->height>UINT32_MAX))RET(EOVERFLOW);
	bits=color_format_bits(fb->format);
	if(unlikely(!bits||bits>UINT32_MAX))RET(ENOTSUP);
	memzero(var,sizeof(*var));
	var->xres=var->xres_virtual=(__u32)fb->width;
	var->yres=var->yres_virtual=(__u32)fb->height;
	var->bits_per_pixel=(__u32)bits;
	var->activate=FB_ACTIVATE_NOW;
	/* Linux reports the active area in millimetres and -1 when it is unknown. */
	if(display_get_physical_size(fb->display,&var->width,&var->height)!=0)
		var->height=var->width=UINT32_MAX;
	var->vmode=FB_VMODE_NONINTERLACED;
	CHKRET(fbdev_fill_bitfields(fb->format,var));
	/* fbdev is an opaque background plane even when storage has an X byte. */
	memzero(&var->transp,sizeof(var->transp));
	return 0;
}

static int fbdev_fill_fix(fbdev*fb,struct fb_fix_screeninfo*fix){
	if(unlikely(!fb||!fix||fb->size>UINT32_MAX||fb->stride>UINT32_MAX))RET(EOVERFLOW);
	memzero(fix,sizeof(*fix));
	snprintf(fix->id,sizeof(fix->id),"Auxiliary fb%u",fb->index);
	fix->smem_len=(__u32)fb->size;
	fix->type=FB_TYPE_PACKED_PIXELS;
	fix->visual=FB_VISUAL_TRUECOLOR;
	fix->line_length=(__u32)fb->stride;
	fix->accel=FB_ACCEL_NONE;
	return 0;
}

static bool fbdev_var_matches(const struct fb_var_screeninfo*requested,const struct fb_var_screeninfo*current){
	return requested->xres==current->xres&&requested->yres==current->yres&&requested->xres_virtual==current->xres_virtual&&
		requested->yres_virtual==current->yres_virtual&&requested->xoffset==0&&requested->yoffset==0&&
		requested->bits_per_pixel==current->bits_per_pixel&&requested->grayscale==0&&requested->nonstd==0&&
		requested->vmode==current->vmode&&!memcmp(&requested->red,&current->red,sizeof(current->red))&&
		!memcmp(&requested->green,&current->green,sizeof(current->green))&&!memcmp(&requested->blue,&current->blue,sizeof(current->blue))&&
		!memcmp(&requested->transp,&current->transp,sizeof(current->transp));
}

static int fbdev_copy_to_user(mm_struct*mm,uint64_t address,const void*value,size_t size){
	if(unlikely(!mm||!address))RET(EFAULT);
	return mm_copy_to_user(mm,(uintn_t)address,value,size)==0?0:EFAULT;
}

static int fbdev_copy_from_user(mm_struct*mm,void*value,uint64_t address,size_t size){
	if(unlikely(!mm||!address))RET(EFAULT);
	return mm_copy_from_user(mm,value,(uintn_t)address,size)==0?0:EFAULT;
}

int fbdev_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result){
	fbdev*fb;
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;
	struct fb_var_screeninfo current;
	struct fb_vblank vblank;
	display_layer_info info;
	display_layer_state state;
	__u32 crtc;
	int r;
	if(result)*result=0;
	CHKRET(fbdev_lock(fo,&fb));
	switch(action){
		case FBIOGET_FSCREENINFO:
			r=fbdev_fill_fix(fb,&fix);
			if(!r)r=fbdev_copy_to_user(mm,value,&fix,sizeof(fix));
			break;
		case FBIOGET_VSCREENINFO:
			r=fbdev_fill_var(fb,&var);
			if(!r)r=fbdev_copy_to_user(mm,value,&var,sizeof(var));
			break;
		case FBIOPUT_VSCREENINFO:
			if((r=fbdev_copy_from_user(mm,&var,value,sizeof(var)))!=0)break;
			r=fbdev_fill_var(fb,&current);
			if(r)break;
			if(unlikely((var.activate&FB_ACTIVATE_MASK)!=FB_ACTIVATE_NOW&&(var.activate&FB_ACTIVATE_MASK)!=FB_ACTIVATE_TEST)){
				r=EINVAL;
				break;
			}
			if(unlikely(!fbdev_var_matches(&var,&current))){
				r=EINVAL;
				break;
			}
			r=fbdev_copy_to_user(mm,value,&current,sizeof(current));
			if(!r&&(var.activate&FB_ACTIVATE_MASK)!=FB_ACTIVATE_TEST)r=display_layer_refresh_owned(fb->layer,fb);
			break;
		case FBIOPAN_DISPLAY:
			if((r=fbdev_copy_from_user(mm,&var,value,sizeof(var)))!=0)break;
			r=fbdev_fill_var(fb,&current);
			if(r)break;
			if(unlikely(!fbdev_var_matches(&var,&current)||(var.vmode&FB_VMODE_YWRAP))){
				r=EINVAL;
				break;
			}
			r=fbdev_copy_to_user(mm,value,&current,sizeof(current));
			if(!r)r=display_layer_refresh_owned(fb->layer,fb);
			break;
		case FBIOBLANK:
			if(unlikely(value>FB_BLANK_POWERDOWN)){
				r=EINVAL;
				break;
			}
			r=display_layer_get_info(fb->layer,&info);
			if(r)break;
			state=info.state;
			state.visible=value==FB_BLANK_UNBLANK;
			r=display_layer_set_owned_state(fb->layer,&state,fb);
			if(!r)r=display_layer_refresh_owned(fb->layer,fb);
			break;
		case FBIO_WAITFORVSYNC:
			if((r=fbdev_copy_from_user(mm,&crtc,value,sizeof(crtc)))!=0)break;
			(void)crtc;
			r=display_layer_refresh_owned(fb->layer,fb);
			break;
		case FBIOGET_VBLANK:
			r=display_layer_get_info(fb->layer,&info);
			if(r)break;
			memzero(&vblank,sizeof(vblank));
			vblank.flags=FB_VBLANK_HAVE_COUNT;
			vblank.count=(__u32)info.frame;
			r=fbdev_copy_to_user(mm,value,&vblank,sizeof(vblank));
			break;
		case FBIOGETCMAP:
		case FBIOPUTCMAP:
			r=ENOTSUP;
			break;
		default:
			r=ENOTTY;
			break;
	}
	mutex_unlock(&fb->lock);
	return r;
}

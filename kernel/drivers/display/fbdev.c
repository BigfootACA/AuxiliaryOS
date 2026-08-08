/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible framebuffer character devices backed by display layers.
 */

#define TAG "fbdev"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<linux/fb.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/filesystem.h>
#include<kernel/vma.h>
#include<kernel/fault.h>
#include<kernel/devtmpfs.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/driver/display.h>

#define FBDEV_MAJOR 29
#define FBDEV_LAYER_ID_BASE UINT32_C(0x40000000)

typedef struct fbdev fbdev;
struct fbdev{
	mutex lock;
	device*display;
	display_layer*layer;
	screen*screen;
	void*allocation;
	size_t size,map_size;
	size_t width,height,stride;
	color_format format;
	unsigned index;
	bool registered;
};

static fbdev*framebuffers[FB_MAX];
static spinlock fbdev_registry_lock=spinlock_initiator;
static const file_operations fbdev_fops;

_Static_assert(sizeof(struct fb_bitfield)==12,"Linux fb bitfield ABI");
_Static_assert(sizeof(struct fb_var_screeninfo)==160,"Linux fb variable ABI");
#if __SIZEOF_POINTER__ == 8
_Static_assert(sizeof(struct fb_fix_screeninfo)==80,"Linux fb fixed ABI");
#else
_Static_assert(sizeof(struct fb_fix_screeninfo)==68,"Linux fb fixed ABI");
#endif

static int fbdev_open(file*fo,void*data){
	fbdev*fb=data;
	if(unlikely(!fo||!fb||!fb->registered))RET(ENODEV);
	fo->private=fb;
	return 0;
}

static int fbdev_close(file*fo){
	if(unlikely(!fo))RET(EINVAL);
	fo->private=NULL;
	return 0;
}

static int fbdev_lock(file*fo,fbdev**result){
	fbdev*fb=fo?fo->private:NULL;
	int r;
	if(result)*result=NULL;
	if(unlikely(!fb||!result))RET(EBADF);
	if(unlikely((r=mutex_lock(&fb->lock))!=0))return r;
	if(unlikely(!fb->registered||!fb->layer||!fb->screen)){
		mutex_unlock(&fb->lock);
		RET(ENODEV);
	}
	*result=fb;
	return 0;
}

static int fbdev_read(file*fo,void*buffer,size_t length,size_t*done){
	fbdev*fb;
	size_t copy;
	uintn_t flags;
	int r;
	if(unlikely(!buffer||!done))RET(EINVAL);
	*done=0;
	CHKRET(fbdev_lock(fo,&fb));
	if(unlikely(fo->pos<0)){r=EINVAL;goto out;}
	if((size_t)fo->pos>=fb->size){r=0;goto out;}
	copy=MIN(length,fb->size-(size_t)fo->pos);
	flags=spinlock_lock_irqsave(&fb->screen->lock);
	if(unlikely(fb->screen->changing||fb->screen->flushing))r=EBUSY;
	else{
		memcpy(buffer,(const uint8_t*)fb->screen->buffer+(size_t)fo->pos,copy);
		fo->pos+=(off_t)copy,*done=copy,r=0;
	}
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
out:
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_write(file*fo,const void*buffer,size_t length,size_t*done){
	fbdev*fb;
	area dirty;
	size_t copy,start,end;
	uintn_t flags;
	int r;
	if(unlikely(!buffer||!done))RET(EINVAL);
	*done=0;
	CHKRET(fbdev_lock(fo,&fb));
	if(unlikely(fo->pos<0)){r=EINVAL;goto out;}
	if((size_t)fo->pos>=fb->size){r=0;goto out;}
	start=(size_t)fo->pos;
	copy=MIN(length,fb->size-start),end=start+copy;
	dirty=(area){
		{0,start/fb->stride},
		{fb->width,MIN(fb->height,(end+fb->stride-1)/fb->stride)},
	};
	flags=spinlock_lock_irqsave(&fb->screen->lock);
	if(unlikely(fb->screen->changing||fb->screen->flushing))r=EBUSY;
	else{
		memcpy((uint8_t*)fb->screen->buffer+start,buffer,copy);
		r=screen_mark_dirty_locked(fb->screen,&dirty);
	}
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
	if(r)goto out;
	fo->pos+=(off_t)copy,*done=copy;
	r=display_layer_refresh_owned(fb->layer,fb);
out:
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_set_pos(file*fo,off_t pos){
	fbdev*fb;
	int r;
	CHKRET(fbdev_lock(fo,&fb));
	if(unlikely(pos<0||(uint64_t)pos>fb->size))r=EINVAL;
	else fo->pos=pos,r=0;
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_get_pos(file*fo,off_t*pos){
	if(unlikely(!fo||!pos||!fo->private))RET(EBADF);
	*pos=fo->pos;
	return 0;
}

static int fbdev_get_size(file*fo,size_t*size){
	fbdev*fb=fo?fo->private:NULL;
	if(unlikely(!fb||!size||!fb->registered))RET(EBADF);
	*size=fb->size;
	return 0;
}

static int fbdev_map(
	file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag
){
	fbdev*fb=fo?fo->private:NULL;
	uintn_t flags;
	if(unlikely(!fb||!address||!fb->registered))RET(EBADF);
	if(unlikely(offset<0||(size_t)offset>fb->map_size||
	   length>fb->map_size-(size_t)offset))RET(EINVAL);
	if(unlikely(flag!=FILE_READ&&flag!=FILE_WRITE))RET(EINVAL);
	flags=spinlock_lock_irqsave(&fb->screen->lock);
	if(unlikely(fb->screen->changing||fb->screen->flushing)){
		spinlock_unlock_irqrestore(&fb->screen->lock,flags);
		RET(EBUSY);
	}
	*address=(uintptr_t)fb->screen->buffer+(size_t)offset;
	spinlock_unlock_irqrestore(&fb->screen->lock,flags);
	return 0;
}

static int fbdev_fill_bitfields(
	color_format format,struct fb_var_screeninfo*var
){
#define FIELD(_member,_offset,_length) do{ \
	var->_member.offset=(_offset); \
	var->_member.length=(_length); \
}while(0)
	switch(format){
		case FORMAT_RGB565:
			FIELD(red,0,5);FIELD(green,5,6);FIELD(blue,11,5);break;
		case FORMAT_BGR565:
			FIELD(red,11,5);FIELD(green,5,6);FIELD(blue,0,5);break;
		case FORMAT_RGBA5551:
			FIELD(red,0,5);FIELD(green,5,5);FIELD(blue,10,5);FIELD(transp,15,1);break;
		case FORMAT_BGRA5551:
			FIELD(red,10,5);FIELD(green,5,5);FIELD(blue,0,5);FIELD(transp,15,1);break;
		case FORMAT_ARGB1555:
			FIELD(red,1,5);FIELD(green,6,5);FIELD(blue,11,5);FIELD(transp,0,1);break;
		case FORMAT_ABGR1555:
			FIELD(red,11,5);FIELD(green,6,5);FIELD(blue,1,5);FIELD(transp,0,1);break;
		case FORMAT_RGBA5658:
			FIELD(red,0,5);FIELD(green,5,6);FIELD(blue,11,5);FIELD(transp,16,8);break;
		case FORMAT_BGRA5658:
			FIELD(red,11,5);FIELD(green,5,6);FIELD(blue,0,5);FIELD(transp,16,8);break;
		case FORMAT_ARGB8565:
			FIELD(red,8,5);FIELD(green,13,6);FIELD(blue,19,5);FIELD(transp,0,8);break;
		case FORMAT_ABGR8565:
			FIELD(red,19,5);FIELD(green,13,6);FIELD(blue,8,5);FIELD(transp,0,8);break;
		case FORMAT_RGB888:
			FIELD(red,0,8);FIELD(green,8,8);FIELD(blue,16,8);break;
		case FORMAT_BGR888:
			FIELD(red,16,8);FIELD(green,8,8);FIELD(blue,0,8);break;
		case FORMAT_ARGB8888:
			FIELD(red,8,8);FIELD(green,16,8);FIELD(blue,24,8);FIELD(transp,0,8);break;
		case FORMAT_ABGR8888:
			FIELD(red,24,8);FIELD(green,16,8);FIELD(blue,8,8);FIELD(transp,0,8);break;
		case FORMAT_BGRA8888:
			FIELD(red,16,8);FIELD(green,8,8);FIELD(blue,0,8);FIELD(transp,24,8);break;
		case FORMAT_RGBA8888:
			FIELD(red,0,8);FIELD(green,8,8);FIELD(blue,16,8);FIELD(transp,24,8);break;
		case FORMAT_ARGB2101010:
			FIELD(red,2,10);FIELD(green,12,10);FIELD(blue,22,10);FIELD(transp,0,2);break;
		case FORMAT_ABGR2101010:
			FIELD(red,22,10);FIELD(green,12,10);FIELD(blue,2,10);FIELD(transp,0,2);break;
		case FORMAT_RGBA1010102:
			FIELD(red,0,10);FIELD(green,10,10);FIELD(blue,20,10);FIELD(transp,30,2);break;
		case FORMAT_BGRA1010102:
			FIELD(red,20,10);FIELD(green,10,10);FIELD(blue,0,10);FIELD(transp,30,2);break;
		default:RET(ENOTSUP);
	}
#undef FIELD
	return 0;
}

static int fbdev_fill_var(fbdev*fb,struct fb_var_screeninfo*var){
	size_t bits;
	if(unlikely(!fb||!var||fb->width>UINT32_MAX||fb->height>UINT32_MAX))
		RET(EOVERFLOW);
	bits=color_format_bits(fb->format);
	if(unlikely(!bits||bits>UINT32_MAX))RET(ENOTSUP);
	memzero(var,sizeof(*var));
	var->xres=var->xres_virtual=(__u32)fb->width;
	var->yres=var->yres_virtual=(__u32)fb->height;
	var->bits_per_pixel=(__u32)bits;
	var->activate=FB_ACTIVATE_NOW;
	var->height=var->width=UINT32_MAX;
	var->vmode=FB_VMODE_NONINTERLACED;
	CHKRET(fbdev_fill_bitfields(fb->format,var));
	/* fbdev is an opaque background plane even when storage has an X byte. */
	memzero(&var->transp,sizeof(var->transp));
	return 0;
}

static int fbdev_fill_fix(fbdev*fb,struct fb_fix_screeninfo*fix){
	if(unlikely(!fb||!fix||fb->size>UINT32_MAX||fb->stride>UINT32_MAX))
		RET(EOVERFLOW);
	memzero(fix,sizeof(*fix));
	snprintf(fix->id,sizeof(fix->id),"Auxiliary fb%u",fb->index);
	fix->smem_len=(__u32)fb->size;
	fix->type=FB_TYPE_PACKED_PIXELS;
	fix->visual=FB_VISUAL_TRUECOLOR;
	fix->line_length=(__u32)fb->stride;
	fix->accel=FB_ACCEL_NONE;
	return 0;
}

static bool fbdev_var_matches(
	const struct fb_var_screeninfo*requested,
	const struct fb_var_screeninfo*current
){
	return requested->xres==current->xres&&requested->yres==current->yres&&
	       requested->xres_virtual==current->xres_virtual&&
	       requested->yres_virtual==current->yres_virtual&&
	       requested->xoffset==0&&requested->yoffset==0&&
	       requested->bits_per_pixel==current->bits_per_pixel&&
	       requested->grayscale==0&&requested->nonstd==0&&
	       requested->vmode==current->vmode&&
	       !memcmp(&requested->red,&current->red,sizeof(current->red))&&
	       !memcmp(&requested->green,&current->green,sizeof(current->green))&&
	       !memcmp(&requested->blue,&current->blue,sizeof(current->blue))&&
	       !memcmp(&requested->transp,&current->transp,sizeof(current->transp));
}

static int fbdev_copy_to_user(
	mm_struct*mm,uint64_t address,const void*value,size_t size
){
	if(unlikely(!mm||!address))RET(EFAULT);
	return mm_copy_to_user(mm,(uintn_t)address,value,size)==0?0:EFAULT;
}

static int fbdev_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	fbdev*fb;
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var,current;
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
			if(unlikely(!mm||!value||mm_copy_from_user(
			   mm,&var,(uintn_t)value,sizeof(var))!=0)){r=EFAULT;break;}
			r=fbdev_fill_var(fb,&current);
			if(r)break;
			if(unlikely((var.activate&FB_ACTIVATE_MASK)!=FB_ACTIVATE_NOW&&
			   (var.activate&FB_ACTIVATE_MASK)!=FB_ACTIVATE_TEST)){r=EINVAL;break;}
			if(unlikely(!fbdev_var_matches(&var,&current))){r=EINVAL;break;}
			r=fbdev_copy_to_user(mm,value,&current,sizeof(current));
			if(!r&&(var.activate&FB_ACTIVATE_MASK)!=FB_ACTIVATE_TEST)
				r=display_layer_refresh_owned(fb->layer,fb);
			break;
		case FBIOPAN_DISPLAY:
			if(unlikely(!mm||!value||mm_copy_from_user(
			   mm,&var,(uintn_t)value,sizeof(var))!=0)){r=EFAULT;break;}
			r=fbdev_fill_var(fb,&current);
			if(r)break;
			if(unlikely(!fbdev_var_matches(&var,&current)||
			   (var.vmode&FB_VMODE_YWRAP))){r=EINVAL;break;}
			r=fbdev_copy_to_user(mm,value,&current,sizeof(current));
			if(!r)r=display_layer_refresh_owned(fb->layer,fb);
			break;
		case FBIOBLANK:
			if(unlikely(value>FB_BLANK_POWERDOWN)){r=EINVAL;break;}
			r=display_layer_get_info(fb->layer,&info);
			if(r)break;
			state=info.state,state.visible=value==FB_BLANK_UNBLANK;
			r=display_layer_set_owned_state(fb->layer,&state,fb);
			if(!r)r=display_layer_refresh_owned(fb->layer,fb);
			break;
		case FBIO_WAITFORVSYNC:
			if(unlikely(!mm||!value||mm_copy_from_user(
			   mm,&crtc,(uintn_t)value,sizeof(crtc))!=0)){r=EFAULT;break;}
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
		case FBIOPUTCMAP:r=ENOTSUP;break;
		default:r=ENOTTY;break;
	}
	mutex_unlock(&fb->lock);
	return r;
}

static int fbdev_sync(file*fo){
	fbdev*fb;
	area full;
	int r;
	CHKRET(fbdev_lock(fo,&fb));
	full=(area){{0,0},{fb->width,fb->height}};
	r=screen_mark_dirty(fb->screen,&full);
	if(!r)r=display_layer_refresh_owned(fb->layer,fb);
	mutex_unlock(&fb->lock);
	return r;
}

static bool fbdev_mapping_matches(const file*fo,const void*data){
	return fo&&fo->ops==&fbdev_fops&&fo->private==data;
}

static void fbdev_storage_changed(display_layer*layer,const void*owner){
	(void)layer;
	mm_invalidate_file_mappings(fbdev_mapping_matches,owner);
}

static const file_operations fbdev_fops={
	.open=fbdev_open,
	.close=fbdev_close,
	.read=fbdev_read,
	.write=fbdev_write,
	.ioctl=fbdev_ioctl,
	.map=fbdev_map,
	.sync=fbdev_sync,
	.set_pos=fbdev_set_pos,
	.get_pos=fbdev_get_pos,
	.get_size=fbdev_get_size,
};

static int fbdev_reserve_index(unsigned*index){
	uintn_t flags;
	if(unlikely(!index))RET(EINVAL);
	flags=spinlock_lock_irqsave(&fbdev_registry_lock);
	for(unsigned i=0;i<FB_MAX;i++)if(!framebuffers[i]){
		framebuffers[i]=(fbdev*)(uintptr_t)1;
		*index=i;
		spinlock_unlock_irqrestore(&fbdev_registry_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&fbdev_registry_lock,flags);
	RET(ENOSPC);
}

static void fbdev_release_index(unsigned index){
	uintn_t flags=spinlock_lock_irqsave(&fbdev_registry_lock);
	if(index<FB_MAX&&framebuffers[index]==(fbdev*)(uintptr_t)1)
		framebuffers[index]=NULL;
	spinlock_unlock_irqrestore(&fbdev_registry_lock,flags);
}

static int fbdev_attach(device*display){
	display_layer_state state={
		.z=INT32_MIN,.opacity=255,.visible=true,.opaque=true,
	};
	display_mode mode;
	screen*output;
	fbdev*fb=NULL;
	size_t required,map_size;
	bool hardware;
	unsigned index=0;
	char name[16];
	int r;
	if(unlikely(!display||display->status!=DEVICE_PROBING))RET(ENODEV);
	if((r=display_mode_current(display,NULL,&mode))!=0)return r;
	if(unlikely(!(output=display_get_screen(display))))RET(ENODEV);
	if(unlikely(mode.width>UINT32_MAX||mode.height>UINT32_MAX||
	   mode.stride>UINT32_MAX))RET(EOVERFLOW);
	CHKRET(display_mode_required_size(&mode,&required));
	if(unlikely(required>UINT32_MAX||required>SIZE_MAX-PAGE_SIZE+1))RET(EOVERFLOW);
	map_size=round_up(required,PAGE_SIZE);
	CHKRET(fbdev_reserve_index(&index));
	if(unlikely(!(fb=zalloc(sizeof(*fb))))){r=ENOMEM;goto fail_index;}
	if(unlikely(!(fb->allocation=vzalloc(map_size)))){r=ENOMEM;goto fail_fb;}
	mutex_init(&fb->lock,"fbdev");
	fb->display=display,fb->size=required,fb->map_size=map_size;
	fb->width=mode.width,fb->height=mode.height,fb->stride=mode.stride;
	fb->format=mode.format,fb->index=index;
	hardware=display_has_hardware_layers(display);
	if(hardware)r=display_layer_create_owned_with_state(
		display,&fb->layer,FBDEV_LAYER_ID_BASE+index,fb->allocation,map_size,
		mode.width,mode.height,mode.stride,mode.format,&state,fb
	);
	else{
		if(unlikely(output->width!=mode.width||output->height!=mode.height||
		   output->stride!=mode.stride||output->format!=mode.format||
		   !output->buffer||((uintptr_t)output->buffer%PAGE_SIZE)!=0)){
			r=EINVAL;
			goto fail_buffer;
		}
		r=display_layer_create_owned_primary(
			display,&fb->layer,FBDEV_LAYER_ID_BASE+index,
			fb->allocation,map_size,mode.width,mode.height,
			mode.stride,mode.format,&state,fb,fbdev_storage_changed
		);
	}
	if(r)goto fail_buffer;
	if(unlikely(!(fb->screen=display_layer_get_owned_screen(fb->layer,fb)))){
		r=ENODEV;
		goto fail_layer;
	}
	snprintf(name,sizeof(name),"fb%u",index);
	if((r=devfs_register(
	   name,FILE_CHAR,makedev(FBDEV_MAJOR,index),
	   S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&fbdev_fops,fb
	))!=0)goto fail_layer;
	fb->registered=true;
	spinlock_lock(&fbdev_registry_lock);
	framebuffers[index]=fb;
	spinlock_unlock(&fbdev_registry_lock);
	dev_info(display,"registered /dev/%s (%zux%zu, %zu bpp)",
		name,mode.width,mode.height,color_format_bits(mode.format));
	return 0;
fail_layer:
	(void)display_layer_destroy_owned(fb->layer,fb);
fail_buffer:
	vfree(fb->allocation);
fail_fb:
	free(fb);
fail_index:
	fbdev_release_index(index);
	return r;
}

static display_client fbdev_client={.added=fbdev_attach};

static void fbdev_init(void){
	int r=display_client_register(&fbdev_client);
	if(r&&r!=EALREADY)log_warn("register display client failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(fbdev_init);

/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Window character-device ABI operations.
 */

#define TAG "window-device"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/vma.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/bootlogo.h>
#include<kernel/video/color.h>
#include<kernel/video/seat.h>
#include<kernel/video/window.h>
#include"device-private.h"

_Static_assert(sizeof(struct window_ioctl_caps)==64,"window caps ABI");
_Static_assert(sizeof(struct window_ioctl_create)==64,"window create ABI");
_Static_assert(sizeof(struct window_ioctl_info)==112,"window info ABI");
_Static_assert(sizeof(struct window_ioctl_position)==32,"window position ABI");
_Static_assert(sizeof(struct window_ioctl_resize)==32,"window resize ABI");
_Static_assert(sizeof(struct window_ioctl_border)==24,"window border ABI");
_Static_assert(sizeof(struct window_ioctl_value)==16,"window value ABI");
_Static_assert(sizeof(struct window_ioctl_damage)==32,"window damage ABI");
_Static_assert(sizeof(struct window_ioctl_present)==24,"window present ABI");
_Static_assert(sizeof(struct window_ioctl_desktop)==32,"window desktop ABI");
_Static_assert(sizeof(struct window_accessibility_node)==128,"window accessibility node ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_set)==64,"window accessibility set ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_owner)==48,"window accessibility owner ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_window)==64,"window accessibility window ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_read)==96,"window accessibility read ABI");
_Static_assert(sizeof(struct window_ioctl_accessibility_action)==64,"window accessibility action ABI");
_Static_assert(sizeof(struct window_ioctl_blit2d)==48,"window blit2d ABI");
_Static_assert(sizeof(struct window_ioctl_blit2d_status)==48,"window blit2d status ABI");

typedef struct window_staging{
	void*buffer;
	size_t buffer_size;
	size_t map_size;
	size_t width;
	size_t height;
	size_t stride;
	color_format format;
}window_staging;

#define WINDOW_FILE_CREATE_RETRY_LIMIT 2000U
#define WINDOW_FILE_INFO_RETRY_LIMIT 250U

static int window_file_window_info_retry(window*win,window_info*result){
	unsigned retries=0;
	int r,sleep_result;
	do{
		r=window_get_info(win,result);
		if(r!=EBUSY||!sched_is_enabled()||retries>=WINDOW_FILE_INFO_RETRY_LIMIT)break;
		if((sleep_result=task_msleep_interruptible(1))!=0)return sleep_result;
		retries++;
	}while(r==EBUSY);
	return r;
}

static int window_uapi_copy_from(
	mm_struct*mm,void*dst,uint64_t address,size_t size
){
	if(unlikely(!mm||!dst||!address))RET(EFAULT);
	if(unlikely(mm_copy_from_user(mm,dst,(uintn_t)address,size)!=0))RET(EFAULT);
	return 0;
}

static int window_uapi_copy_to(
	mm_struct*mm,uint64_t address,const void*src,size_t size
){
	if(unlikely(!mm||!src||!address))RET(EFAULT);
	if(unlikely(mm_copy_to_user(mm,(uintn_t)address,src,size)!=0))RET(EFAULT);
	return 0;
}

static bool window_uapi_version(uint32_t version){
	return version==WINDOW_ABI_VERSION;
}

static int window_uapi_format(uint32_t value,color_format*format){
	if(!format)RET(EINVAL);
	switch(value){
		case WINDOW_FORMAT_RGB565:*format=FORMAT_RGB565;break;
		case WINDOW_FORMAT_BGR565:*format=FORMAT_BGR565;break;
		case WINDOW_FORMAT_RGB888:*format=FORMAT_RGB888;break;
		case WINDOW_FORMAT_BGR888:*format=FORMAT_BGR888;break;
		case WINDOW_FORMAT_ARGB8888:*format=FORMAT_ARGB8888;break;
		case WINDOW_FORMAT_ABGR8888:*format=FORMAT_ABGR8888;break;
		case WINDOW_FORMAT_BGRA8888:*format=FORMAT_BGRA8888;break;
		case WINDOW_FORMAT_RGBA8888:*format=FORMAT_RGBA8888;break;
		default:RET(ENOTSUP);
	}
	return 0;
}

static uint32_t window_uapi_format_value(color_format format){
	switch(format){
		case FORMAT_RGB565:return WINDOW_FORMAT_RGB565;
		case FORMAT_BGR565:return WINDOW_FORMAT_BGR565;
		case FORMAT_RGB888:return WINDOW_FORMAT_RGB888;
		case FORMAT_BGR888:return WINDOW_FORMAT_BGR888;
		case FORMAT_ARGB8888:return WINDOW_FORMAT_ARGB8888;
		case FORMAT_ABGR8888:return WINDOW_FORMAT_ABGR8888;
		case FORMAT_BGRA8888:return WINDOW_FORMAT_BGRA8888;
		case FORMAT_RGBA8888:return WINDOW_FORMAT_RGBA8888;
		default:return 0;
	}
}

static color window_uapi_color(uint32_t value){
	return color_gen_argb(
		(uint8_t)(value>>24),(uint8_t)(value>>16),
		(uint8_t)(value>>8),(uint8_t)value
	);
}

static uint32_t window_uapi_color_value(color value){
	return ((uint32_t)value.alpha<<24)|((uint32_t)value.red<<16)|
		((uint32_t)value.green<<8)|value.blue;
}

static int window_uapi_area(
	const struct window_ioctl_damage*request,const window_info*info,area*result
){
	if(unlikely(!request||!info||!result))RET(EINVAL);
	if(request->flags&~WINDOW_DAMAGE_FULL)RET(EINVAL);
	if(request->flags&WINDOW_DAMAGE_FULL){
		*result=(area){{0,0},{info->config.width,info->config.height}};
		return 0;
	}
	if(request->x>info->config.width||request->y>info->config.height||
		request->width>info->config.width-request->x||request->height>info->config.height-request->y)RET(EINVAL);
	*result=(area){{request->x,request->y},{
		(uint64_t)request->x+request->width,
		(uint64_t)request->y+request->height
	}};
	if(!request->width||!request->height)RET(EINVAL);
	return 0;
}

int window_file_fill_info(window_file*opened,struct window_ioctl_info*result){
	window_info info;
	window_desktop_info desktop_info;
	window_desktop*desktop;
	int r;
	if(unlikely(!opened||!result||!opened->win))RET(ENODEV);
	if((r=window_file_window_info_retry(opened->win,&info))!=0)return r;
	if(unlikely(
		info.config.width>UINT32_MAX||info.config.height>UINT32_MAX||
		info.frame_width>UINT32_MAX||info.frame_height>UINT32_MAX||
		info.config.border_width>UINT32_MAX
	))RET(EOVERFLOW);
	desktop=window_get_desktop(opened->win);
	if(unlikely(!desktop))RET(ENODEV);
	r=window_desktop_get_info(desktop,&desktop_info);
	window_desktop_put(desktop);
	if(r)return r;
	memzero(result,sizeof(*result));
	result->version=WINDOW_ABI_VERSION;
	if(info.config.visible)result->flags|=WINDOW_CREATE_VISIBLE;
	if(info.config.input_ignore)result->flags|=WINDOW_CREATE_NO_INPUT;
	if(info.config.keyboard_focus_ignore)
		result->flags|=WINDOW_CREATE_NO_KEYBOARD_FOCUS;
	result->id=info.config.id;
	result->desktop_id=desktop_info.id;
	result->x=info.config.x,result->y=info.config.y;
	result->width=info.config.width,result->height=info.config.height;
	result->frame_width=info.frame_width,result->frame_height=info.frame_height;
	result->border_width=info.config.border_width;
	result->format=window_uapi_format_value(info.config.format);
	result->border_argb=window_uapi_color_value(info.config.border_color);
	result->opacity=info.config.opacity,result->z=info.z;
	result->stride=opened->stride,result->buffer_size=opened->buffer_size;
	result->map_size=opened->map_size;
	result->generation=info.generation,result->frame=info.frame;
	return 0;
}
int window_file_queue_configure(
	window_file*opened,uint64_t cookie,uint32_t flags
){
	if(unlikely(flags&~WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED))RET(EINVAL);
	window_file_queue_event(opened,WINDOW_EVENT_CONFIGURE,flags,cookie,0);
	return 0;
}

/* minimum_map keeps at least that much mappable, whatever the new size needs. */
static int window_file_alloc_staging(
	size_t width,size_t height,color_format format,size_t minimum_map,
	window_staging*result
){
	size_t bytes,stride,size,map_size;
	if(unlikely(!result||!width||!height))RET(EINVAL);
	memzero(result,sizeof(*result));
	bytes=color_format_bytes(format);
	if(unlikely(!bytes||width>SIZE_MAX/bytes))RET(EOVERFLOW);
	stride=width*bytes;
	if(unlikely(height>SIZE_MAX/stride))RET(EOVERFLOW);
	size=height*stride;
	if(unlikely(size>SIZE_MAX-(PAGE_SIZE-1)))RET(EOVERFLOW);
	map_size=MAX(round_up(size,PAGE_SIZE),minimum_map);
	if(unlikely(!(result->buffer=vzalloc(map_size))))RET(ENOMEM);
	result->buffer_size=size,result->map_size=map_size;
	result->width=width,result->height=height,result->stride=stride;
	result->format=format;
	return 0;
}

static void window_file_install_staging(window_file*opened,const window_staging*staging){
	uintn_t flags=spinlock_lock_irqsave(&opened->mapping_lock);
	opened->staging=staging->buffer;
	opened->buffer_size=staging->buffer_size;
	opened->map_size=staging->map_size;
	opened->width=staging->width,opened->height=staging->height;
	opened->stride=staging->stride,opened->format=staging->format;
	spinlock_unlock_irqrestore(&opened->mapping_lock,flags);
}

int window_file_create_retry(
	window_desktop*desktop,const window_config*config,window**result,
	unsigned retry_limit
){
	unsigned retries=0;
	int r,sleep_result;
	do{
		r=window_create_on_desktop(desktop,config,result);
		if(r!=EBUSY||!sched_is_enabled()||retries>=retry_limit)break;
		if((sleep_result=task_msleep_interruptible(1))!=0)return sleep_result;
		retries++;
	}while(r==EBUSY);
	return r;
}

int window_file_create(
	window_file*opened,struct window_ioctl_create*request
){
	window_config config;
	window_info info;
	window_desktop*desktop=NULL;
	window*win=NULL;
	window_staging staging;
	color_format format=FORMAT_NONE;
	int r;
	if(unlikely(!opened||!request||!window_uapi_version(request->version)))RET(EINVAL);
	if(unlikely(request->flags&~WINDOW_CREATE_FLAGS))RET(EINVAL);
	if((r=window_uapi_format(request->format,&format))!=0)return r;
	if(unlikely(!request->width||!request->height||request->opacity>UINT8_MAX))RET(EINVAL);
	if(opened->win)RET(EBUSY);
	if(request->desktop_id==WINDOW_UAPI_DESKTOP_ACTIVE)
		r=window_compositor_active_desktop(opened->device->compositor,&desktop);
	else r=window_compositor_find_desktop(opened->device->compositor,request->desktop_id,&desktop);
	if(r)return r;
	config=(window_config){
		.id=request->id==WINDOW_UAPI_ID_AUTO?WINDOW_ID_AUTO:request->id,
		.x=request->x,.y=request->y,
		.width=request->width,.height=request->height,
		.border_width=request->border_width,.format=format,
		.border_color=window_uapi_color(request->border_argb),
		.opacity=(uint8_t)request->opacity,
		.visible=(request->flags&WINDOW_CREATE_VISIBLE)!=0,
		.input_ignore=(request->flags&WINDOW_CREATE_NO_INPUT)!=0,
		.keyboard_focus_ignore=(request->flags&WINDOW_CREATE_NO_KEYBOARD_FOCUS)!=0,
	};
	if((r=window_file_alloc_staging(config.width,config.height,format,0,&staging))!=0){
		window_desktop_put(desktop);
		return r;
	}
	r=window_file_create_retry(
		desktop,&config,&win,WINDOW_FILE_CREATE_RETRY_LIMIT
	);
	window_desktop_put(desktop);
	if(r){
		vfree(staging.buffer);
		return r;
	}
	/* A new window is mapped anew; the last one's buffer is no longer drawn into. */
	window_file_release_orphan(opened);
	opened->win=win;
	window_file_install_staging(opened,&staging);
	r=window_file_window_info_retry(win,&info);
	if(r){
		(void)window_file_destroy_surface(opened,false);
		return r;
	}
	window_file_bind_surface(opened,info.config.id);
	request->id=info.config.id;
	request->version=WINDOW_ABI_VERSION;
	window_file_queue_configure(opened,request->cookie,0);
	window_device_manager_notify(opened,WINDOW_EVENT_MANAGER_ADDED);
	if(opened->device->seat)(void)window_seat_refresh(opened->device->seat);
	return 0;
}

int window_file_resize(window_file*opened,struct window_ioctl_resize*request){
	window_info info;
	window_staging staging;
	void*old_staging;
	size_t old_width,old_height,old_stride,bytes,copy_width,copy_height;
	int r;
	if(unlikely(!opened||!request||!window_uapi_version(request->version)))RET(EINVAL);
	if(unlikely(!opened->win))RET(ENODEV);
	if(unlikely(request->flags||!request->width||!request->height))RET(EINVAL);
	if((r=window_file_window_info_retry(opened->win,&info))!=0)return r;
	bytes=color_format_bytes(info.config.format);
	/*
	 * The client may be drawing into its current mapping right now and sees
	 * the new size only with the configure event below. Its pages refault
	 * into the new buffer, so the buffer must reach as far as the old
	 * mapping did, or a shrink turns its next store into a fault.
	 */
	if((r=window_file_alloc_staging(
		request->width,request->height,info.config.format,opened->map_size,&staging
	))!=0)return r;
	old_staging=opened->staging;
	old_width=opened->width,old_height=opened->height,old_stride=opened->stride;
	copy_width=MIN(old_width,staging.width),copy_height=MIN(old_height,staging.height);
	for(size_t y=0;y<copy_height;y++)memcpy(
		(uint8_t*)staging.buffer+y*staging.stride,
		(const uint8_t*)old_staging+y*old_stride,copy_width*bytes
	);
	if((r=window_resize(opened->win,request->width,request->height))!=0){
		vfree(staging.buffer);
		return r;
	}
	window_file_install_staging(opened,&staging);
	(void)mm_invalidate_file_mappings(window_file_mapping_matches,opened);
	vfree(old_staging);
	request->version=WINDOW_ABI_VERSION;
	window_file_queue_configure(
		opened,request->cookie,WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED
	);
	return 0;
}

static int window_file_present(window_file*opened,struct window_ioctl_present*request){
	window_info info;
	area dirty;
	int r;
	if(unlikely(!opened||!request||!window_uapi_version(request->version)))RET(EINVAL);
	if(unlikely(!opened->win))RET(ENODEV);
	if(unlikely(request->flags&~WINDOW_PRESENT_UPLOAD_FULL))RET(EINVAL);
	if(request->flags&WINDOW_PRESENT_UPLOAD_FULL){
		if((r=window_file_window_info_retry(opened->win,&info))!=0)return r;
		dirty=(area){{0,0},{info.config.width,info.config.height}};
		r=window_upload(opened->win,opened->staging,opened->buffer_size,opened->stride,&dirty);
		if(!r)r=window_present(opened->win,&dirty);
	}else{
		screen*scr;
		/*
		 * Present this window into the one scanout. window_compositor_commit
		 * restacks every surface and display_refresh's leftover fullscreen
		 * dirty; that is a full-scene present, not a window flip, and it is
		 * what made the sixth client look like a product limit.
		 */
		scr=window_get_screen(opened->win);
		if(scr&&screen_get_dirty(scr,&dirty))
			r=window_present(opened->win,&dirty);
		else r=window_present(opened->win,NULL);
	}
	if(!r){
		r=window_file_window_info_retry(opened->win,&info);
		if(!r){
			request->version=WINDOW_ABI_VERSION;
			request->frame=info.frame;
			window_file_queue_event(opened,WINDOW_EVENT_FRAME,0,request->cookie,request->frame);
		}
	}
	return r;
}

int window_file_damage(window_file*opened,struct window_ioctl_damage*request){
	window_info info;
	area dirty;
	int r;
	if(unlikely(!opened||!request||!window_uapi_version(request->version)))RET(EINVAL);
	if(unlikely(!opened->win))RET(ENODEV);
	if((r=window_file_window_info_retry(opened->win,&info))!=0)return r;
	if((r=window_uapi_area(request,&info,&dirty))!=0)return r;
	return window_upload(opened->win,opened->staging,opened->buffer_size,opened->stride,&dirty);
}

static int window_file_find_desktop(
	window_file*opened,uint32_t id,window_desktop**desktop
){
	if(unlikely(!opened||!desktop))RET(EINVAL);
	if(id==WINDOW_UAPI_DESKTOP_ACTIVE)
		return window_compositor_active_desktop(opened->device->compositor,desktop);
	return window_compositor_find_desktop(opened->device->compositor,id,desktop);
}

int window_device_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	window_file*opened=fo?fo->private:NULL;
	int r=0;
	if(result)*result=0;
	if(unlikely(!opened||!mm))RET(EBADF);
	if((r=mutex_lock(&opened->control_lock))!=0)return r;
	switch(action){
		case WINDOW_IOC_GET_CAPS:{
			struct window_ioctl_caps caps={
				.version=WINDOW_ABI_VERSION,
				.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
					WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_BORDER|
					WINDOW_FEATURE_OPACITY|WINDOW_FEATURE_RESTACK|
					WINDOW_FEATURE_DESKTOPS|WINDOW_FEATURE_INPUT|
					WINDOW_FEATURE_TITLE|WINDOW_FEATURE_MANAGER|
					WINDOW_FEATURE_CLIPBOARD|WINDOW_FEATURE_ACCESSIBILITY|
					WINDOW_FEATURE_BLIT2D|WINDOW_FEATURE_MANAGER_SNAPSHOT|
					WINDOW_FEATURE_MANAGER_CAPTURE|WINDOW_FEATURE_NO_KEYBOARD_FOCUS|
					WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS,
				.output_index=opened->device->index,
			};
			display_mode mode;
			screen_info output_info;
			screen*output=display_get_screen(opened->device->display);
			if(!output)r=ENODEV;
			else if(screen_get_info(output,&output_info)!=0||display_mode_current(opened->device->display,NULL,&mode)!=0)r=ENODEV;
			else if(mode.width>UINT32_MAX||mode.height>UINT32_MAX)r=EOVERFLOW;
			else{
				caps.width=mode.width,caps.height=mode.height;
				caps.preferred_format=window_uapi_format_value(mode.format);
				caps.output_generation=output_info.generation;
				caps.supported_formats=
					WINDOW_FORMAT_BIT(WINDOW_FORMAT_RGB565)|
					WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGR565)|
					WINDOW_FORMAT_BIT(WINDOW_FORMAT_RGB888)|
					WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGR888)|
					WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)|
					WINDOW_FORMAT_BIT(WINDOW_FORMAT_ABGR8888)|
					WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888)|
					WINDOW_FORMAT_BIT(WINDOW_FORMAT_RGBA8888);
				if(!display_get_physical_size(opened->device->display,&caps.width_mm,&caps.height_mm)&&
					!display_get_dpi(opened->device->display,&caps.dpi_x,&caps.dpi_y))
					caps.features|=WINDOW_FEATURE_PHYSICAL_SIZE;
				else caps.width_mm=caps.height_mm=caps.dpi_x=caps.dpi_y=0;
				if(window_uapi_copy_to(mm,value,&caps,sizeof(caps))!=0)r=EFAULT;
			}
			display_put_screen(output);
			break;
		}
		case WINDOW_IOC_CREATE:{
			struct window_ioctl_create request;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))==0){
				r=window_file_create(opened,&request);
				if(!r&&window_uapi_copy_to(mm,value,&request,sizeof(request))!=0)r=EFAULT;
			}
			break;
		}
		case WINDOW_IOC_DESTROY:
			r=window_file_destroy_surface(opened,true);
			break;
		case WINDOW_IOC_GET_INFO:{
			struct window_ioctl_info info;
			r=window_file_fill_info(opened,&info);
			if(!r&&window_uapi_copy_to(mm,value,&info,sizeof(info))!=0)r=EFAULT;
			break;
		}
		case WINDOW_IOC_MOVE:{
			struct window_ioctl_position request;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))==0){
				if(!window_uapi_version(request.version))r=EINVAL;
				else if(!opened->win)r=ENODEV;
				else r=window_move(opened->win,request.x,request.y);
				if(!r)r=window_file_queue_configure(opened,request.cookie,0);
				if(!r&&!window_ignores_input(opened->win))
					window_device_manager_notify(opened,WINDOW_EVENT_MANAGER_CHANGED);
			}
			break;
		}
		case WINDOW_IOC_RESIZE:{
			struct window_ioctl_resize request;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))==0){
				r=window_file_resize(opened,&request);
				if(!r)window_device_manager_notify(opened,WINDOW_EVENT_MANAGER_CHANGED);
				if(!r&&window_uapi_copy_to(mm,value,&request,sizeof(request))!=0)r=EFAULT;
			}
			break;
		}
		case WINDOW_IOC_SET_BORDER:{
			struct window_ioctl_border request;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))==0){
				if(!window_uapi_version(request.version))r=EINVAL;
				else if(!opened->win)r=ENODEV;
				else r=window_set_border(opened->win,request.width,window_uapi_color(request.argb));
				if(!r)r=window_file_queue_configure(opened,request.cookie,0);
				if(!r&&!window_ignores_input(opened->win))
					window_device_manager_notify(opened,WINDOW_EVENT_MANAGER_CHANGED);
			}
			break;
		}
		case WINDOW_IOC_SET_VISIBLE:
		case WINDOW_IOC_SET_OPACITY:
		case WINDOW_IOC_RESTACK:{
			struct window_ioctl_value request;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))==0){
				if(!window_uapi_version(request.version))r=EINVAL;
				else if(!opened->win)r=ENODEV;
				else if(action==WINDOW_IOC_SET_VISIBLE)r=window_set_visible(opened->win,request.value!=0);
				else if(action==WINDOW_IOC_SET_OPACITY&&request.value<=UINT8_MAX)
					r=window_set_opacity(opened->win,(uint8_t)request.value);
				else if(action==WINDOW_IOC_SET_OPACITY)r=EINVAL;
				else if(request.value==WINDOW_RESTACK_RAISE)r=window_raise(opened->win);
				else if(request.value==WINDOW_RESTACK_LOWER)r=window_lower(opened->win);
				else r=EINVAL;
				if(!r)r=window_file_queue_configure(opened,request.cookie,0);
				if(!r&&!window_ignores_input(opened->win))
					window_device_manager_notify(opened,WINDOW_EVENT_MANAGER_CHANGED);
			}
			break;
		}
		case WINDOW_IOC_DAMAGE:{
			struct window_ioctl_damage request;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))==0)r=window_file_damage(opened,&request);
			break;
		}
		case WINDOW_IOC_PRESENT:{
			struct window_ioctl_present request;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))==0){
				r=window_file_present(opened,&request);
				if(!r&&window_uapi_copy_to(mm,value,&request,sizeof(request))!=0)r=EFAULT;
			}
			break;
		}
		case WINDOW_IOC_DESKTOP_CREATE:
		case WINDOW_IOC_DESKTOP_DESTROY:
		case WINDOW_IOC_DESKTOP_GET:
		case WINDOW_IOC_DESKTOP_ACTIVATE:
		case WINDOW_IOC_SET_DESKTOP:{
			struct window_ioctl_desktop request;
			window_desktop_info desktop_info;
			window_desktop*desktop=NULL;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))!=0)break;
			if(
				!window_uapi_version(request.version)||
				request.flags&~WINDOW_DESKTOP_QUERY_BY_INDEX||
				(action!=WINDOW_IOC_DESKTOP_GET&&request.flags)
			){r=EINVAL;break;}
			if(action==WINDOW_IOC_DESKTOP_CREATE){
				r=window_desktop_create(opened->device->compositor,request.id==WINDOW_UAPI_ID_AUTO?WINDOW_DESKTOP_ID_AUTO:request.id,&desktop);
				if(!r)r=window_desktop_get_info(desktop,&desktop_info);
				if(!r){
					request.id=desktop_info.id;
					request.window_count=desktop_info.window_count;
					request.generation=desktop_info.generation;
					request.active=desktop_info.active;
				}
				if(desktop)window_desktop_put(desktop);
			}else{
				if(request.flags&WINDOW_DESKTOP_QUERY_BY_INDEX)
					r=window_compositor_find_desktop_index(opened->device->compositor,request.id,&desktop);
				else r=window_file_find_desktop(opened,request.id,&desktop);
				if(r)break;
				if(action==WINDOW_IOC_DESKTOP_DESTROY)r=window_desktop_destroy(desktop);
				else if(action==WINDOW_IOC_DESKTOP_GET){
					r=window_desktop_get_info(desktop,&desktop_info);
					if(!r){
						request.id=desktop_info.id;
						request.window_count=desktop_info.window_count;
						request.generation=desktop_info.generation;
						request.active=desktop_info.active;
					}
				}
				else if(action==WINDOW_IOC_DESKTOP_ACTIVATE)r=window_desktop_activate(desktop);
				else if(action==WINDOW_IOC_SET_DESKTOP){
					if(!opened->win)r=ENODEV;
					else r=window_set_desktop(opened->win,desktop);
				}
				if(action!=WINDOW_IOC_DESKTOP_DESTROY||r)window_desktop_put(desktop);
			}
			if(!r&&action==WINDOW_IOC_SET_DESKTOP)
				window_device_manager_notify(opened,WINDOW_EVENT_MANAGER_CHANGED);
			else if(!r&&(action==WINDOW_IOC_DESKTOP_CREATE||
				action==WINDOW_IOC_DESKTOP_DESTROY||action==WINDOW_IOC_DESKTOP_ACTIVATE))
				window_device_manager_scene_changed(opened->device);
			if(
				!r&&(action==WINDOW_IOC_DESKTOP_CREATE||action==WINDOW_IOC_DESKTOP_GET)&&
				window_uapi_copy_to(mm,value,&request,sizeof(request))!=0
			)r=EFAULT;
			break;
		}
		case WINDOW_IOC_SET_TITLE:
		case WINDOW_IOC_MANAGER_CLAIM:
		case WINDOW_IOC_MANAGER_RELEASE:
		case WINDOW_IOC_MANAGER_STATUS:
		case WINDOW_IOC_MANAGER_WINDOW:
		case WINDOW_IOC_MANAGER_ACTION:
		case WINDOW_IOC_MANAGER_SNAPSHOT:
		case WINDOW_IOC_MANAGER_CAPTURE:
			r=window_device_manager_ioctl(opened,action,value,mm);
			break;
		case WINDOW_IOC_CLIPBOARD_SET:
		case WINDOW_IOC_CLIPBOARD_QUERY:
		case WINDOW_IOC_CLIPBOARD_READ:
			r=window_device_clipboard_ioctl(opened,action,value,mm);
			break;
		case WINDOW_IOC_ACCESSIBILITY_SET:
		case WINDOW_IOC_ACCESSIBILITY_CLAIM:
		case WINDOW_IOC_ACCESSIBILITY_RELEASE:
		case WINDOW_IOC_ACCESSIBILITY_STATUS:
		case WINDOW_IOC_ACCESSIBILITY_WINDOW:
		case WINDOW_IOC_ACCESSIBILITY_READ:
		case WINDOW_IOC_ACCESSIBILITY_ACTION:
			r=window_device_accessibility_ioctl(opened,action,value,mm);
			break;
		case WINDOW_IOC_BLIT2D_FILL:{
			struct window_ioctl_blit2d request;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))==0)
				r=window_file_blit2d_fill(opened,&request);
			break;
		}
		case WINDOW_IOC_BLIT2D_STATUS:{
			struct window_ioctl_blit2d_status status;
			if((r=window_file_blit2d_status(opened,&status))==0&&
				window_uapi_copy_to(mm,value,&status,sizeof(status))!=0)r=EFAULT;
			break;
		}
		case WINDOW_IOC_BOOT_LOGO:{
			struct window_ioctl_boot_logo request;
			if((r=window_uapi_copy_from(mm,&request,value,sizeof(request)))!=0)break;
			if(!window_uapi_version(request.version)||request.reserved||
				(request.flags&~(WINDOW_BOOT_LOGO_EXIT|WINDOW_BOOT_LOGO_DONE|WINDOW_BOOT_LOGO_REVEAL))){
				r=EINVAL;
				break;
			}
			if(request.flags&WINDOW_BOOT_LOGO_REVEAL)r=bootlogo_reveal();
			if(!r&&(request.flags&WINDOW_BOOT_LOGO_EXIT))r=bootlogo_exit(request.x,request.y,request.size);
			if(!r&&(request.flags&WINDOW_BOOT_LOGO_DONE))bootlogo_done();
			break;
		}
		default:r=ENOTTY;break;
	}
	mutex_unlock(&opened->control_lock);
	return r;
}

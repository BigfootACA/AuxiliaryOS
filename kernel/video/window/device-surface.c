/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A client's window, as the bus asks for it:
 *
 *   Caps                       {features, output, formats, format, width,
 *                              height, generation, widthMm, heightMm, dpiX,
 *                              dpiY, formFactor}: what the output is and offers
 *   Create {width, height, format, x?, y?, desktop?, id?, border?,
 *          borderArgb?, opacity?, visible?, noInput?, noKeyboardFocus?,
 *          activity?, cookie?} {id, stride, size, mapSize, pixels}
 *                              Activity windows start hidden and return only id.
 *   Buffer                     {stride, size, mapSize, pixels}: the window's
 *                              buffer now, after a resize someone else made
 *   Destroy
 *   Info                       {id, desktop, x, y, width, height, frameWidth,
 *                              frameHeight, border, format, borderArgb,
 *                              opacity, z, stride, size, mapSize, generation,
 *                              frame, visible, noInput, noKeyboardFocus}
 *   Move {x, y, cookie?}  Resize {width, height, cookie?}
 *   SetBorder {width, argb, cookie?}  SetVisible {visible, cookie?}
 *   SetOpacity {opacity, cookie?}  Restack {raise, cookie?}
 *   SetSolid {generation, argb | null}: every pixel of the buffer is argb, so
 *                              the output need not read it; null, new pixels
 *                              or a new buffer end that. generation is Info's:
 *                              ESTALE if the buffer was replaced since
 *   Damage {x?, y?, width?, height?}: the whole window without a rectangle
 *   Present {full?, cookie?}   {frame}
 *   SetTitle {title}  SetDesktop {desktop}
 *   KeepOpen                   the owner's no to a close request
 *   SetKeyboardFocusable {focusable, take?}: the owner of a shell-role window
 *                              only; take gives it the keyboard focus
 *   DesktopCreate {id?}  DesktopGet {id? | index?}: {id, windows,
 *                              generation, active}
 *   DesktopDestroy, DesktopActivate {id? | index?}
 *   BootLogo {reveal?, exit?, x?, y?, size?, done?}
 *
 * pixels is a writable SHM value: the sealed memfd the window shows, rows
 * of stride bytes. A desktop left out is the active one.
 */

#define TAG "window-surface"
#include<kernel/core/cmdline.h>
#include<kernel/time/timer.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/interaction/display/display.h>
#include<kernel/core/of-tree.h>
#include<kernel/firmware/smbios.h>
#include<kernel/video/bootlogo.h>
#include<kernel/video/color.h>
#include<kernel/task/task-api.h>
#include<kernel/video/seat.h>
#include<kernel/video/window.h>
#include"device-private.h"
#include"window-private.h"

#define WINDOW_CREATE_RETRY_LIMIT 2000U
#define WINDOW_INFO_RETRY_LIMIT 250U

int window_client_window_info_retry(window*win,window_info*result){
	unsigned retries=0;
	int r,sleep_result;
	do{
		r=window_get_info(win,result);
		if(r!=EBUSY||!sched_is_enabled()||retries>=WINDOW_INFO_RETRY_LIMIT)break;
		if((sleep_result=task_msleep_interruptible(1))!=0)return sleep_result;
		retries++;
	}while(r==EBUSY);
	return r;
}

int window_format_from_value(uint32_t value,color_format*format){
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

uint32_t window_format_value(color_format format){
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

color window_color_from_argb(uint32_t value){
	return color_gen_argb(
		(uint8_t)(value>>24),(uint8_t)(value>>16),
		(uint8_t)(value>>8),(uint8_t)value
	);
}

uint32_t window_color_argb(color value){
	return ((uint32_t)value.alpha<<24)|((uint32_t)value.red<<16)|
		((uint32_t)value.green<<8)|value.blue;
}

int window_client_fill_info(window_client*client,window_info*info,uint32_t*desktop_id){
	window_desktop_info desktop_info;
	window_desktop*desktop;
	int r;
	if(unlikely(!client||!info||!client->win))RET(ENODEV);
	if((r=window_client_window_info_retry(client->win,info))!=0)return r;
	if(unlikely(
		info->config.width>UINT32_MAX||info->config.height>UINT32_MAX||
		info->frame_width>UINT32_MAX||info->frame_height>UINT32_MAX||
		info->config.border_width>UINT32_MAX
	))RET(EOVERFLOW);
	if(!desktop_id)return 0;
	if(unlikely(!(desktop=window_get_desktop(client->win))))RET(ENODEV);
	r=window_desktop_get_info(desktop,&desktop_info);
	window_desktop_put(desktop);
	if(!r)*desktop_id=desktop_info.id;
	return r;
}

int window_client_create_retry(
	window_desktop *desktop, const window_config *config,
	window **result, unsigned int retry_limit
)
{
	return window_create_on_desktop_retry(desktop, config, result, retry_limit);
}

static int window_find_desktop(window_device*windowdev,uint32_t id,window_desktop**desktop){
	if(id==WINDOW_UAPI_DESKTOP_ACTIVE)return window_compositor_active_desktop(windowdev->compositor,desktop);
	return window_compositor_find_desktop(windowdev->compositor,id,desktop);
}

/* The desktop a request names by id or index, the active one with neither. */
static int window_request_desktop(window_request*request,window_desktop**desktop){
	uint32_t value;
	int r;
	if((r=window_arg_u32(request,"index",&value))==0)
		return window_compositor_find_desktop_index(request->device->compositor,value,desktop);
	if(r!=ENOENT)return r;
	if((r=window_arg_u32(request,"id",&value))==ENOENT)value=WINDOW_UAPI_DESKTOP_ACTIVE;
	else if(r)return r;
	return window_find_desktop(request->device,value,desktop);
}

static uint64_t window_request_cookie(window_request*request){
	uint64_t cookie=0;
	(void)window_arg_uint(request,"cookie",UINT64_MAX,&cookie);
	return cookie;
}

	/* Keep requested rectangles local, clipping against the bordered client
	 * content that is actually visible on the current output. */
void window_client_update_effective(
	window_client*client,const window_info*info
){
	display_mode mode;
	int64_t output_width,output_height,origin_x,origin_y;
	int64_t visible_left,visible_top,visible_right,visible_bottom;
	if(!client||!info)return;
	client->gesture_exclusion_effective_count=0;
	if(display_mode_current(client->device->display,NULL,&mode)!=0||
		mode.width>(size_t)INT64_MAX||mode.height>(size_t)INT64_MAX){
		output_width=(int64_t)info->config.width;
		output_height=(int64_t)info->config.height;
	}else{
		output_width=(int64_t)mode.width;
		output_height=(int64_t)mode.height;
	}
	if(info->config.x>INT64_MAX-(int64_t)info->config.border_width||
		info->config.y>INT64_MAX-(int64_t)info->config.border_width)return;
	origin_x=info->config.x+(int64_t)info->config.border_width;
	origin_y=info->config.y+(int64_t)info->config.border_width;
	visible_left=origin_x<0?-origin_x:0;
	visible_top=origin_y<0?-origin_y:0;
	visible_right=info->config.width;
	visible_bottom=info->config.height;
	if(origin_x<0)visible_right=output_width-origin_x;
	else if(origin_x>output_width)visible_right=0;
	else if(output_width-origin_x<visible_right)
		visible_right=output_width-origin_x;
	if(origin_y<0)visible_bottom=output_height-origin_y;
	else if(origin_y>output_height)visible_bottom=0;
	else if(output_height-origin_y<visible_bottom)
		visible_bottom=output_height-origin_y;
	if(visible_right>(int64_t)info->config.width)visible_right=info->config.width;
	if(visible_bottom>(int64_t)info->config.height)visible_bottom=info->config.height;
	if(visible_left<0)visible_left=0;
	if(visible_top<0)visible_top=0;
	if(visible_right<visible_left)visible_right=visible_left;
	if(visible_bottom<visible_top)visible_bottom=visible_top;
	for(size_t index=0;index<client->gesture_exclusion_count;index++){
		const window_gesture_exclusion*requested=&client->gesture_exclusions[index];
		int64_t left=requested->x,top=requested->y;
		int64_t right=left+(int64_t)requested->width;
		int64_t bottom=top+(int64_t)requested->height;
		if(left<visible_left)left=visible_left;
		if(top<visible_top)top=visible_top;
		if(right>visible_right)right=visible_right;
		if(bottom>visible_bottom)bottom=visible_bottom;
		if(right<=left||bottom<=top)continue;
		client->gesture_exclusion_effective[client->gesture_exclusion_effective_count++]=
			(window_gesture_exclusion){
				.x=(int32_t)left,.y=(int32_t)top,
				.width=(uint32_t)(right-left),.height=(uint32_t)(bottom-top),
			};
	}
}

static int window_caps_dpi(
	const display_mode*mode,uint32_t width_mm,uint32_t height_mm,
	uint32_t*dpi_x,uint32_t*dpi_y
){
	uint64_t x,y;
	if(!mode||!width_mm||!height_mm||!dpi_x||!dpi_y)return EINVAL;
	x=((uint64_t)mode->width*254U+(uint64_t)width_mm*5U)/
		((uint64_t)width_mm*10U);
	y=((uint64_t)mode->height*254U+(uint64_t)height_mm*5U)/
		((uint64_t)height_mm*10U);
	if(!x||!y||x>UINT32_MAX||y>UINT32_MAX)return ERANGE;
	*dpi_x=(uint32_t)x,*dpi_y=(uint32_t)y;
	return 0;
}

/* The window's buffer as an answer: shared with the client to draw into. */
static int window_reply_buffer(window_request*request,const window_staging*staging){
	window_reply_uint(request,"stride",staging->stride);
	window_reply_uint(request,"size",staging->buffer_size);
	window_reply_uint(request,"mapSize",staging->map_size);
	return window_reply_shm(request,"pixels",staging->memfd,staging->map_size,true);
}

static bool window_output_has_manager(window_device*device){
	uintn_t flags=spinlock_lock_irqsave(&device->clients_lock);
	bool claimed=device->manager!=NULL;
	spinlock_unlock_irqrestore(&device->clients_lock,flags);
	return claimed;
}

/* Enclosures with a fixed keyboard: portable, laptop, notebook, sub notebook and convertible. */
static bool window_chassis_is_laptop(void){
	uint8_t chassis=smbios_chassis_type();
	return chassis==0x08||chassis==0x09||chassis==0x0A||chassis==0x0E||chassis==0x1F;
}

uint32_t window_form_factor_from_output(const of_node*node){
	const char*name;
	int length=0;
	if(!node)return WINDOW_FORM_FACTOR_UNKNOWN;
	name=of_property_string((of_node*)node,"form-factor",0,&length);
	if(!name||length<=0)return WINDOW_FORM_FACTOR_UNKNOWN;
	if(length==7&&!memcmp(name,"desktop",7))return WINDOW_FORM_FACTOR_DESKTOP;
	if(length==8&&!memcmp(name,"handheld",8))return WINDOW_FORM_FACTOR_HANDHELD;
	if(length==6&&!memcmp(name,"tablet",6))return WINDOW_FORM_FACTOR_TABLET;
	return WINDOW_FORM_FACTOR_UNKNOWN;
}

static void window_safe_area_rotate_rect(
	uint32_t rotation,uint32_t native_width,uint32_t native_height,
	uint32_t*x,uint32_t*y,uint32_t*width,uint32_t*height
){
	uint32_t x0=*x,y0=*y,w=*width,h=*height;
	uint32_t x1=x0+w,y1=y0+h;
	switch(rotation){
	case 90:*x=y0,*y=native_width-x1,*width=h,*height=w;break;
	case 180:*x=native_width-x1,*y=native_height-y1;break;
	case 270:*x=native_height-y1,*y=x0,*width=h,*height=w;break;
	default:break;
	}
}

/* Convert panel geometry from scanout coordinates to the output's logical axes. */
static void window_safe_area_rotate(
	display_safe_area*area,uint32_t rotation,uint32_t native_width,uint32_t native_height
){
	uint32_t corner[DISPLAY_SAFE_AREA_CORNER_COUNT];
	if(!area||area->invalid||area->cutout_count>DISPLAY_SAFE_AREA_CUTOUT_MAX)return;
	if(rotation!=90&&rotation!=180&&rotation!=270)return;
	if(area->clip.kind==DISPLAY_CLIP_RECT)
		window_safe_area_rotate_rect(rotation,native_width,native_height,
			&area->clip.x,&area->clip.y,&area->clip.width,&area->clip.height);
	else if(area->clip.kind==DISPLAY_CLIP_CIRCLE){
		uint32_t cx=area->clip.cx,cy=area->clip.cy;
		switch(rotation){
		case 90:area->clip.cx=cy,area->clip.cy=native_width-1U-cx;break;
		case 180:area->clip.cx=native_width-1U-cx,area->clip.cy=native_height-1U-cy;break;
		case 270:area->clip.cx=native_height-1U-cy,area->clip.cy=cx;break;
		}
	}
	for(size_t index=0;index<area->cutout_count;index++)
		window_safe_area_rotate_rect(rotation,native_width,native_height,
			&area->cutouts[index].x,&area->cutouts[index].y,
			&area->cutouts[index].width,&area->cutouts[index].height);
	memcpy(corner,area->corner_radius,sizeof(corner));
	switch(rotation){
	case 90:
		area->corner_radius[0]=corner[1],area->corner_radius[1]=corner[2];
		area->corner_radius[2]=corner[3],area->corner_radius[3]=corner[0];
		break;
	case 180:
		area->corner_radius[0]=corner[2],area->corner_radius[1]=corner[3];
		area->corner_radius[2]=corner[0],area->corner_radius[3]=corner[1];
		break;
	case 270:
		area->corner_radius[0]=corner[3],area->corner_radius[1]=corner[0];
		area->corner_radius[2]=corner[1],area->corner_radius[3]=corner[2];
		break;
	}
}

int window_method_caps(window_request*request){
	window_device*windowdev=request->device;
	uint32_t features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_BORDER|
		WINDOW_FEATURE_OPACITY|WINDOW_FEATURE_RESTACK|
		WINDOW_FEATURE_DESKTOPS|WINDOW_FEATURE_INPUT|
		WINDOW_FEATURE_TITLE|WINDOW_FEATURE_MANAGER|
		WINDOW_FEATURE_CLIPBOARD|WINDOW_FEATURE_ACCESSIBILITY|
		WINDOW_FEATURE_BLIT2D|WINDOW_FEATURE_MANAGER_SNAPSHOT|
		WINDOW_FEATURE_MANAGER_CAPTURE|WINDOW_FEATURE_NO_KEYBOARD_FOCUS|
		WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS|WINDOW_FEATURE_INPUT_MODES;
	if(windowdev->eink_capable)features|=WINDOW_FEATURE_EINK;
	uint32_t width_mm=0,height_mm=0,dpi_x=0,dpi_y=0;
	uint32_t form_factor=WINDOW_FORM_FACTOR_UNKNOWN;
	display_safe_area safe_area;
	display_mode mode;
	display_geometry_snapshot snapshot;
	screen_info output_info;
	uint32_t rotation=0;
	size_t logical_width=0,logical_height=0;
	display_device*display=display_from_device(windowdev->display);
	int r;
	if(unlikely(!display))return ENODEV;
	if((r=display_get_geometry_snapshot(windowdev->display,&snapshot))!=0)return r;
	safe_area=snapshot.safe_area,mode=snapshot.mode,output_info=snapshot.scanout;
	width_mm=snapshot.width_mm,height_mm=snapshot.height_mm;
	rotation=snapshot.rotation;
	logical_width=snapshot.logical_width,logical_height=snapshot.logical_height;
	if(mode.width>UINT32_MAX||mode.height>UINT32_MAX)return EOVERFLOW;
	if(mode.width!=output_info.width||mode.height!=output_info.height)return ESTALE;
	if(logical_width>UINT32_MAX||logical_height>UINT32_MAX)return EOVERFLOW;
	if(display->sink_type==DISPLAY_SINK_EXTERNAL||display->sink_type==DISPLAY_SINK_TELEVISION)
		features|=WINDOW_FEATURE_EXTERNAL_OUTPUT;
	if(display->sink_type==DISPLAY_SINK_TELEVISION)features|=WINDOW_FEATURE_TV_SINK;
	if(!(features&WINDOW_FEATURE_EXTERNAL_OUTPUT)){
		if(input_count_keyboard_docks())features|=WINDOW_FEATURE_KEYBOARD_DOCK;
		if(input_count_typing_keyboards())features|=WINDOW_FEATURE_KEYBOARD_INPUT;
		if(input_count_pointers())features|=WINDOW_FEATURE_POINTER_INPUT;
	}
	if(width_mm&&height_mm&&window_caps_dpi(&mode,width_mm,height_mm,&dpi_x,&dpi_y)==0){
		features|=WINDOW_FEATURE_PHYSICAL_SIZE;
		if(rotation==90||rotation==270){
			uint32_t swap=width_mm;
			width_mm=height_mm,height_mm=swap;
			swap=dpi_x,dpi_x=dpi_y,dpi_y=swap;
		}
	}else width_mm=height_mm=dpi_x=dpi_y=0;
	form_factor=window_form_factor_from_output(&windowdev->display->of);
	/* A laptop stays one with a touch panel; the output's own description still wins. */
	if(form_factor==WINDOW_FORM_FACTOR_UNKNOWN&&!(features&WINDOW_FEATURE_EXTERNAL_OUTPUT)&&
		window_chassis_is_laptop())form_factor=WINDOW_FORM_FACTOR_DESKTOP;
		window_safe_area_rotate(&safe_area,rotation,(uint32_t)mode.width,(uint32_t)mode.height);
		if(display_safe_area_validate(&safe_area,(uint32_t)logical_width,
			(uint32_t)logical_height)!=0)
			display_safe_area_invalidate(&safe_area);
	if(!safe_area.invalid&&!display_safe_area_empty(&safe_area))
		features|=WINDOW_FEATURE_SAFE_AREA;
	else display_safe_area_clear(&safe_area);
	if(windowdev->seat&&window_seat_has_touch(windowdev->seat,windowdev->index))
		features|=WINDOW_FEATURE_TOUCH_INPUT;
	if(windowdev->seat&&window_seat_has_stylus(windowdev->seat,windowdev->index))
		features|=WINDOW_FEATURE_STYLUS_INPUT;
	window_reply_uint(request,"features",features);
	window_reply_uint(request,"output",windowdev->index);
	window_reply_uint(request,"formats",
		WINDOW_FORMAT_BIT(WINDOW_FORMAT_RGB565)|WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGR565)|
		WINDOW_FORMAT_BIT(WINDOW_FORMAT_RGB888)|WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGR888)|
		WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)|WINDOW_FORMAT_BIT(WINDOW_FORMAT_ABGR8888)|
		WINDOW_FORMAT_BIT(WINDOW_FORMAT_BGRA8888)|WINDOW_FORMAT_BIT(WINDOW_FORMAT_RGBA8888)
	);
	window_reply_uint(request,"format",window_format_value(mode.format));
	window_reply_uint(request,"width",logical_width);
	window_reply_uint(request,"height",logical_height);
	window_reply_uint(request,"rotation",rotation);
	window_reply_uint(request,"generation",output_info.generation);
	window_reply_uint(request,"widthMm",width_mm);
	window_reply_uint(request,"heightMm",height_mm);
	window_reply_uint(request,"dpiX",dpi_x);
	window_reply_uint(request,"dpiY",dpi_y);
	window_reply_uint(request,"formFactor",form_factor);
	if(features&WINDOW_FEATURE_SAFE_AREA){
		if(safe_area.clip.kind==DISPLAY_CLIP_UNKNOWN)window_reply_null(request,"clip");
		else window_reply_map_begin(request,"clip");
		if(safe_area.clip.kind==DISPLAY_CLIP_RECT){
			window_reply_map_string(request,"kind","rect");
			window_reply_map_begin(request,"rect");
			window_reply_map_uint(request,"x",safe_area.clip.x);
			window_reply_map_uint(request,"y",safe_area.clip.y);
			window_reply_map_uint(request,"width",safe_area.clip.width);
			window_reply_map_uint(request,"height",safe_area.clip.height);
			window_reply_map_end(request);
		}else if(safe_area.clip.kind==DISPLAY_CLIP_CIRCLE){
			window_reply_map_string(request,"kind","circle");
			window_reply_map_begin(request,"center");
			window_reply_map_uint(request,"x",safe_area.clip.cx);
			window_reply_map_uint(request,"y",safe_area.clip.cy);
			window_reply_map_end(request);
			window_reply_map_uint(request,"radius",safe_area.clip.radius);
		}
		if(safe_area.clip.kind!=DISPLAY_CLIP_UNKNOWN)window_reply_map_end(request);
		window_reply_array_begin(request,"cutoutRects");
		for(size_t index=0;index<safe_area.cutout_count;index++){
			window_reply_array_uint(request,safe_area.cutouts[index].x);
			window_reply_array_uint(request,safe_area.cutouts[index].y);
			window_reply_array_uint(request,safe_area.cutouts[index].width);
			window_reply_array_uint(request,safe_area.cutouts[index].height);
		}
		window_reply_array_end(request);
		window_reply_array_begin(request,"cornerRadii");
		for(size_t index=0;index<DISPLAY_SAFE_AREA_CORNER_COUNT;index++)
			window_reply_array_uint(request,safe_area.corner_radius[index]);
		window_reply_array_end(request);
	}
	window_reply_bool(request,"eink",windowdev->eink_capable);
	window_reply_uint(request,"refreshHz",windowdev->eink_refresh_hz);
	window_reply_uint(request,"updateMs",windowdev->eink_update_ms);
	window_reply_uint(request,"partialLimit",windowdev->eink_partial_limit);
	window_reply_uint(request,"waveformModes",0);
	window_reply_bool(request,"temperatureSupported",windowdev->eink_temperature_supported);
	if(windowdev->eink_temperature_supported)
		window_reply_int(request,"temperatureMillidegrees",windowdev->eink_temperature_millidegrees);
	return 0;
}

static bool window_service_unit_allowed(const char*unit){
	static const char*const smoke_units[]={
		"handheld-shell-smoke-wm",
		"handheld-shell-smoke-desktop",
		"handheld-shell-smoke-mobile",
		"handheld-shell-smoke-handheld",
#ifdef CONFIG_SELFTEST
		"desktop-shell-input-session",
#endif
	};
	if(!unit||!unit[0])return false;
	if(!strcmp(unit,"desktop-session"))return true;
	for(size_t i=0;i<sizeof(smoke_units)/sizeof(*smoke_units);i++)
		if(!strcmp(unit,smoke_units[i]))return true;
	return false;
}

static bool window_service_lease_valid(const task*caller){
	return caller&&caller->aux_role==AUX_ROLE_SERVICE&&
		caller->aux_role_instance&&caller->aux_role_image&&
		window_service_unit_allowed(caller->aux_role_unit);
}

bool window_role_authorized(uint32_t role,const task*caller){
	if(!role)return true;
	return window_service_lease_valid(caller);
}

static bool window_role_call_authorized(window_request*request,uint32_t role){
	pid_t pid,tgid;
	task*caller;
	bool allowed;
	if(!role)return true;
	if(!request||!request->call)return false;
	ipcbus_kcall_sender(request->call,&pid,&tgid,NULL);
	if(pid<=0||tgid<=0)return false;
	caller=task_find_get(pid);
	if(!caller)return false;
	allowed=caller->tgid==tgid&&window_role_authorized(role,caller);
	task_put(caller);
	return allowed;
}

/* The system UI shows its own windows, but only while its caller still holds the service lease. */
static bool window_app_under_manager(window_request*request,uint32_t role){
	window_client*client=request->client;
	window_device*device=client->device;
	bool granted=role!=WINDOW_ROLE_NONE&&window_role_call_authorized(request,role);
	uintn_t irq=spinlock_lock_irqsave(&device->clients_lock);
	bool managed=client->owner_uid&&!granted&&device->manager;
	spinlock_unlock_irqrestore(&device->clients_lock,irq);
	return managed;
}

static uint64_t window_next_birth(void){
	static spinlock lock=spinlock_initiator;
	static uint64_t last;
	uintn_t irq=spinlock_lock_irqsave(&lock);
	uint64_t birth=last<INT64_MAX?++last:0;
	spinlock_unlock_irqrestore(&lock,irq);
	return birth;
}

#ifdef CONFIG_FULL_SELFTEST
static unsigned ambient_test_brightness=173;
static bool ambient_test_power=true;

static bool window_panel_test_enabled(window_request*request){
	return request->device->index==0&&cmdline_lookup("watch_ambient_panel_fixture")>=0;
}
#endif

int window_method_panel_brightness(window_request*request){
	device*dev=request->device->display;
	display_device*display;
	screen*output;
	uint32_t level=0,maximum=0;
	uid_t uid;
	int r=window_arg_u32(request,"level",&level);
	bool write=r==0;

	if(r&&r!=ENOENT)return r;
	ipcbus_kcall_creds(request->call,&uid,NULL);
	if(uid)return EACCES;
#ifdef CONFIG_FULL_SELFTEST
	if(window_panel_test_enabled(request)){
		if(write){
			if(level>255)return ERANGE;
			__atomic_store_n(&ambient_test_brightness,level,__ATOMIC_RELAXED);
		}else{
			window_reply_uint(request,"level",
				__atomic_load_n(&ambient_test_brightness,__ATOMIC_RELAXED));
			window_reply_uint(request,"maximum",255);
			window_reply_bool(request,"on",
				__atomic_load_n(&ambient_test_power,__ATOMIC_RELAXED));
		}
		return 0;
	}
#endif
	if(!(output=display_get_screen(dev)))return ENODEV;
	display=display_from_device(dev);
	r=display&&display->panel_brightness?
		display->panel_brightness(display,&level,&maximum,write):ENOTSUP;
	display_put_screen(output);
	if(!r&&!write){
		window_reply_uint(request,"level",level);
		window_reply_uint(request,"maximum",maximum);
	}
	return r;
}

int window_method_panel_power(window_request*request){
	device*dev=request->device->display;
	display_device*display;
	screen*output;
	bool on;
	uid_t uid;
	int r=window_arg_require(window_arg_bool(request,"on",&on));

	if(r)return r;
	ipcbus_kcall_creds(request->call,&uid,NULL);
	if(uid)return EACCES;
#ifdef CONFIG_FULL_SELFTEST
	if(window_panel_test_enabled(request)){
		__atomic_store_n(&ambient_test_power,on,__ATOMIC_RELAXED);
		return 0;
	}
#endif
	if(!(output=display_get_screen(dev)))return ENODEV;
	display=display_from_device(dev);
	r=display&&display->panel_power?display->panel_power(display,on):ENOTSUP;
	display_put_screen(output);
	return r;
}

int window_method_create(window_request*request){
	window_client*client=request->client;
	uint32_t width,height,format_value,desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,id=WINDOW_UAPI_ID_AUTO;
	uint32_t capabilities=0;
	uint32_t border=0,border_argb=0,opacity=UINT8_MAX,role=WINDOW_ROLE_NONE;
	int64_t x=0,y=0;
	bool visible=false,no_input=false,no_keyboard_focus=false,uncached=false,monitor_ui=false,activity=false,secure_input=false;
	char application[WINDOW_APPLICATION_ID_MAX]={0};
	window_config config;
	window_info info;
	window_desktop*desktop=NULL;
	window*win=NULL;
	window_staging staging={0};
	color_format format=FORMAT_NONE;
	int r;
	if((r=window_arg_require(window_arg_u32(request,"width",&width)))||
		(r=window_arg_require(window_arg_u32(request,"height",&height)))||
		(r=window_arg_require(window_arg_u32(request,"format",&format_value))))return r;
	if((r=window_arg_int(request,"x",&x))&&r!=ENOENT)return r;
	if((r=window_arg_int(request,"y",&y))&&r!=ENOENT)return r;
	if((r=window_arg_u32(request,"desktop",&desktop_id))&&r!=ENOENT)return r;
	if((r=window_arg_u32(request,"id",&id))&&r!=ENOENT)return r;
	if((r=window_arg_u32(request,"border",&border))&&r!=ENOENT)return r;
	if((r=window_arg_u32(request,"borderArgb",&border_argb))&&r!=ENOENT)return r;
	if((r=window_arg_u32(request,"opacity",&opacity))&&r!=ENOENT)return r;
	if((r=window_arg_u32(request,"capabilities",&capabilities))&&r!=ENOENT)return r;
	if(capabilities&~(WINDOW_WINDOW_CAPABILITY_RESIZE|
		WINDOW_WINDOW_CAPABILITY_SPLIT|WINDOW_WINDOW_CAPABILITY_FLOAT|
		WINDOW_WINDOW_CAPABILITY_CLOSE_REQUEST))return EINVAL;
	if((r=window_arg_bool(request,"visible",&visible))&&r!=ENOENT)return r;
	if((r=window_arg_bool(request,"uncached",&uncached))&&r!=ENOENT)return r;
	if((r=window_arg_bool(request,"activity",&activity))&&r!=ENOENT)return r;
	if((r=window_arg_bool(request,"noInput",&no_input))&&r!=ENOENT)return r;
	if((r=window_arg_bool(request,"noKeyboardFocus",&no_keyboard_focus))&&r!=ENOENT)return r;
	if((r=window_arg_bool(request,"monitorUi",&monitor_ui))&&r!=ENOENT)return r;
	if((r=window_arg_string(request,"application",application,sizeof(application)))&&r!=ENOENT)return r;
	if((r=window_arg_u32(request,"role",&role))&&r!=ENOENT)return r;
	if(role>WINDOW_ROLE_IME)return EINVAL;
	if(!window_role_call_authorized(request,role))
		return EACCES;
	if((r=window_arg_bool(request,"secureInput",&secure_input))&&r!=ENOENT)return r;
	if((r=window_format_from_value(format_value,&format))!=0)return r;
	if(unlikely(!width||!height||opacity>UINT8_MAX||(activity&&visible)))RET(EINVAL);
	if(client->win)RET(EBUSY);
	if(client->activity_property)RET(ESTALE);
	if((r=window_client_ui_enable(client,monitor_ui))!=0)return r;
	if(!(client->birth=window_next_birth()))RET(EOVERFLOW);
	if((r=window_find_desktop(client->device,desktop_id,&desktop))!=0)return r;
	config=(window_config){
		.id=id==WINDOW_UAPI_ID_AUTO?WINDOW_ID_AUTO:id,
		.x=x,.y=y,
		.width=width,.height=height,
		.border_width=border,.format=format,
		.border_color=window_color_from_argb(border_argb),
		.opacity=(uint8_t)opacity,
		.visible=visible&&!window_app_under_manager(request,role),
		.input_ignore=no_input,
		.secure_input=secure_input,
		.keyboard_focus_ignore=no_keyboard_focus,
		.role=role,
	};
	if(!activity&&(r=window_staging_alloc(config.width,config.height,format,0,uncached,&staging))!=0){
		window_desktop_put(desktop);
		return r;
	}
	r=window_client_create_retry(desktop,&config,&win,WINDOW_CREATE_RETRY_LIMIT);
	window_desktop_put(desktop);
	if(r){
		window_staging_free(&staging);
		return r;
	}
	client->win=win;
	client->role=role;
	client->secure_input=secure_input;
	client->staging=staging;
	client->uncached=uncached;
	client->capabilities=capabilities;
	__atomic_store_n(&client->close_requested,0,__ATOMIC_RELEASE);
	strlcpy(client->application,application,sizeof(client->application));
	if((r=window_client_window_info_retry(win,&info))!=0){
		(void)window_client_destroy_surface(client,false);
		return r;
	}
	window_client_bind_surface(client,info.config.id);
	r=activity?window_client_activity_create(client):window_reply_buffer(request,&client->staging);
	if(r){
		(void)window_client_destroy_surface(client,false);
		return r;
	}
	window_reply_uint(request,"id",info.config.id);
	window_reply_uint(request,"birth",client->birth);
	window_client_queue_configure(client,window_request_cookie(request),0);
	window_device_manager_notify(client,WINDOW_EVENT_MANAGER_ADDED);
	if(client->device->seat)(void)window_seat_refresh(client->device->seat);
	return 0;
}

int window_method_buffer(window_request*request){
	window_client*client=request->client;
	window_info info;
	int r;
	if(!client->win)RET(ENODEV);
	if(client->activity&&!window_activity_draws(client->activity))RET(EAGAIN);
	if(!client->staging.memfd){
		if((r=window_client_window_info_retry(client->win,&info))!=0)return r;
		if((r=window_staging_alloc(info.config.width,info.config.height,info.config.format,0,
			client->uncached,&client->staging))!=0)return r;
	}
	return window_reply_buffer(request,&client->staging);
}

int window_method_destroy(window_request*request){
	return window_client_destroy_surface(request->client,true);
}

int window_method_info(window_request*request){
	window_client*client=request->client;
	window_info info;
	uint32_t desktop_id=0;
	int r;
	if((r=window_client_fill_info(client,&info,&desktop_id))!=0)return r;
	window_reply_uint(request,"id",info.config.id);
	window_reply_uint(request,"birth",client->birth);
	window_reply_uint(request,"desktop",desktop_id);
	window_reply_int(request,"x",info.config.x);
	window_reply_int(request,"y",info.config.y);
	window_reply_uint(request,"width",info.config.width);
	window_reply_uint(request,"height",info.config.height);
	window_reply_uint(request,"frameWidth",info.frame_width);
	window_reply_uint(request,"frameHeight",info.frame_height);
	window_reply_uint(request,"border",info.config.border_width);
	window_reply_uint(request,"format",window_format_value(info.config.format));
	window_reply_uint(request,"borderArgb",window_color_argb(info.config.border_color));
	window_reply_uint(request,"opacity",info.config.opacity);
	window_reply_int(request,"z",info.z);
	window_reply_uint(request,"stride",client->staging.stride);
	window_reply_uint(request,"size",client->staging.buffer_size);
	window_reply_uint(request,"mapSize",client->staging.map_size);
	window_reply_uint(request,"generation",info.generation);
	window_reply_uint(request,"capabilities",client->capabilities);
	window_reply_key(request,"Navigation");
	ipcbus_write_map_begin(&request->reply);
	window_reply_uint(request,"schema",1);
	window_reply_uint(request,"epoch",client->navigation_epoch);
	window_reply_uint(request,"revision",client->navigation_revision);
	window_reply_string(request,"mode",client->navigation_immersive?"gestures":"buttons");
	window_reply_bool(request,"immersive",client->navigation_immersive);
	window_reply_bool(request,"handleVisible",client->navigation_handle_visible);
	window_reply_bool(request,"backHandler",client->navigation_back_handler);
	ipcbus_write_map_end(&request->reply);
	window_reply_key(request,"GestureExclusion");
	ipcbus_write_map_begin(&request->reply);
	window_reply_uint(request,"schema",1);
	window_reply_uint(request,"epoch",client->gesture_exclusion_epoch);
	window_reply_uint(request,"revision",client->gesture_exclusion_revision);
	window_reply_blob(request,"requestedRects",client->gesture_exclusions,
		client->gesture_exclusion_count*sizeof(client->gesture_exclusions[0]));
	window_client_update_effective(client,&info);
	window_reply_blob(request,"effectiveRects",client->gesture_exclusion_effective,
		client->gesture_exclusion_effective_count*sizeof(client->gesture_exclusion_effective[0]));
	ipcbus_write_map_end(&request->reply);
	window_reply_uint(request,"frame",info.frame);
	window_reply_bool(request,"visible",info.config.visible);
	window_reply_bool(request,"noInput",info.config.input_ignore);
	window_reply_bool(request,"noKeyboardFocus",info.config.keyboard_focus_ignore);
	window_reply_bool(request,"secureInput",info.config.secure_input);
	window_seat_state seat={.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	window_reply_bool(request,"focused",request->device->seat&&
		!window_seat_get_state(request->device->seat,&seat)&&seat.keyboard_focus_id==info.config.id);
	return 0;
}

/* A passive opaque surface can change visibility without changing focus. */
static void window_surface_changed(window_client*client){
	window_info info;
	if(!window_ignores_input(client->win)||window_get_info(client->win,&info)!=0||info.config.opacity==255)
		window_device_manager_notify(client,WINDOW_EVENT_MANAGER_CHANGED);
}

static int window_client_require_owner(window_request*request){
	pid_t pid=0,tgid=0;
	if(!request||!request->client)return EINVAL;
	ipcbus_kcall_sender(request->call,&pid,&tgid,NULL);
	if(request->client->owner_pid&&pid&&request->client->owner_pid!=pid&&
		request->client->owner_pid!=tgid)return EPERM;
	return 0;
}

int window_method_move(window_request*request){
	window_client*client=request->client;
	int64_t x,y;
	int r;
	if((r=window_arg_require(window_arg_int(request,"x",&x)))||
		(r=window_arg_require(window_arg_int(request,"y",&y))))return r;
	if(!client->win)RET(ENODEV);
	if((r=window_move(client->win,x,y))!=0)return r;
	if((r=window_client_queue_configure(client,window_request_cookie(request),0))!=0)return r;
	client->gesture_exclusion_revision++;
	if(!client->gesture_exclusion_revision)client->gesture_exclusion_revision++;
	window_surface_changed(client);
	return 0;
}

int window_client_resize(window_client*client,uint32_t width,uint32_t height,uint64_t cookie){
	window_info info;
	window_staging staging;
	size_t bytes,copy_width,copy_height;
	int r;
	if(unlikely(!client))RET(EINVAL);
	if(unlikely(!client->win))RET(ENODEV);
	if(unlikely(!width||!height))RET(EINVAL);
	if(!client->staging.memfd){
		if((r=window_resize(client->win,width,height))!=0)return r;
		return window_client_queue_configure(client,cookie,0);
	}
	if((r=window_client_window_info_retry(client->win,&info))!=0)return r;
	bytes=color_format_bytes(info.config.format);
	if((r=window_staging_alloc(width,height,info.config.format,0,
		file_mapping_uncached(client->staging.memfd),&staging))!=0)return r;
	copy_width=MIN(client->staging.width,staging.width),copy_height=MIN(client->staging.height,staging.height);
	for(size_t row=0;row<copy_height;row++)memcpy(
		(uint8_t*)staging.buffer+row*staging.stride,
		(const uint8_t*)client->staging.buffer+row*client->staging.stride,copy_width*bytes
	);
	if((r=window_resize(client->win,width,height))!=0){
		window_staging_free(&staging);
		return r;
	}
	/*
	 * The client may be drawing into its current buffer right now, and
	 * learns of the new one from the configure event below: the old one
	 * stays mapped here until it draws into the new.
	 */
	window_client_staging_settled(client);
	client->retired_staging=client->staging;
	client->staging=staging;
	return window_client_queue_configure(client,cookie,WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED);
}

int window_method_resize(window_request*request){
	window_client*client=request->client;
	uint32_t width,height;
	int r;
	if((r=window_arg_require(window_arg_u32(request,"width",&width)))||
		(r=window_arg_require(window_arg_u32(request,"height",&height))))return r;
	if((r=window_client_resize(client,width,height,window_request_cookie(request)))!=0)return r;
	client->gesture_exclusion_count=0;
	client->gesture_exclusion_effective_count=0;
	client->gesture_exclusion_revision++;
	if(!client->gesture_exclusion_revision)client->gesture_exclusion_revision++;
	window_device_manager_notify(client,WINDOW_EVENT_MANAGER_CHANGED);
	return client->activity?0:window_reply_buffer(request,&client->staging);
}

int window_method_set_border(window_request*request){
	window_client*client=request->client;
	uint32_t width,argb;
	int r;
	if((r=window_arg_require(window_arg_u32(request,"width",&width)))||
		(r=window_arg_require(window_arg_u32(request,"argb",&argb))))return r;
	if(!client->win)RET(ENODEV);
	if((r=window_set_border(client->win,width,window_color_from_argb(argb)))!=0)return r;
	if((r=window_client_queue_configure(client,window_request_cookie(request),0))!=0)return r;
	window_surface_changed(client);
	return 0;
}

int window_method_set_visible(window_request*request){
	window_client*client=request->client;
	bool visible;
	int r;
	if((r=window_arg_require(window_arg_bool(request,"visible",&visible))))return r;
	if(!client->win)RET(ENODEV);
	if(visible&&window_app_under_manager(request,client->role))RET(EBUSY);
	if((r=window_set_visible(client->win,visible))!=0)return r;
	if(!visible)window_client_ui_cancel(client);
	/* Without a manager, visibility also grants the active lifecycle state. */
	if(client->activity&&(!visible||!window_output_has_manager(client->device))&&
		(r=window_client_activity_update(client,visible,visible))!=0)return r;
	if((r=window_client_queue_configure(client,window_request_cookie(request),0))!=0)return r;
	window_surface_changed(client);
	return 0;
}

int window_method_set_secure_input(window_request*request){
	window_client*client=request->client;
	bool secure;
	int r;
	if((r=window_arg_require(window_arg_bool(request,"secure",&secure))))return r;
	if(!client->win)RET(ENODEV);
	if((r=window_set_secure_input(client->win,secure))!=0)return r;
	client->secure_input=secure;
	if((r=window_client_queue_configure(client,window_request_cookie(request),0))!=0)return r;
	window_surface_changed(client);
	return 0;
}

int window_method_set_opacity(window_request*request){
	window_client*client=request->client;
	uint32_t opacity;
	bool defer = false;
	int r;
	if((r=window_arg_require(window_arg_u32(request,"opacity",&opacity))))return r;
	r = window_arg_bool(request, "defer", &defer);
	if (r && r != ENOENT)
		return r;
	if(opacity>UINT8_MAX)RET(EINVAL);
	if(!client->win)RET(ENODEV);
	r = window_set_opacity_deferred(client->win, (uint8_t)opacity, defer);
	if (r)
		return r;
	if((r=window_client_queue_configure(client,window_request_cookie(request),0))!=0)return r;
	window_device_manager_notify(client,WINDOW_EVENT_MANAGER_CHANGED);
	return 0;
}

int window_method_set_solid(window_request*request){
	window_client*client=request->client;
	uint64_t generation;
	uint32_t argb=0;
	int r;
	if((r=window_arg_require(window_arg_uint(request,"generation",UINT64_MAX,&generation))))return r;
	bool none=window_arg_null(request,"argb");
	if(!none&&(r=window_arg_require(window_arg_u32(request,"argb",&argb))))return r;
	if(!client->win)RET(ENODEV);
	return window_set_solid(client->win,generation,none?NULL:&argb);
}

int window_method_restack(window_request*request){
	window_client*client=request->client;
	bool raise;
	int r;
	if((r=window_arg_require(window_arg_bool(request,"raise",&raise))))return r;
	if(!client->win)RET(ENODEV);
	if(raise&&window_app_under_manager(request,client->role))RET(EBUSY);
	if((r=raise?window_raise(client->win):window_lower(client->win))!=0)return r;
	if((r=window_client_queue_configure(client,window_request_cookie(request),0))!=0)return r;
	window_surface_changed(client);
	return 0;
}

/* The rectangle a request names, x, y, width and height, or the whole window with none. */
static int window_request_area(window_request*request,const window_info*info,area*result){
	uint32_t x,y,width,height;
	int r;
	if((r=window_arg_u32(request,"width",&width))==ENOENT){
		*result=(area){{0,0},{info->config.width,info->config.height}};
		return 0;
	}
	if(r||(r=window_arg_require(window_arg_u32(request,"height",&height)))||
		(r=window_arg_require(window_arg_u32(request,"x",&x)))||
		(r=window_arg_require(window_arg_u32(request,"y",&y))))return r;
	if(x>info->config.width||y>info->config.height||
		width>info->config.width-x||height>info->config.height-y||!width||!height)RET(EINVAL);
	*result=(area){{x,y},{(uint64_t)x+width,(uint64_t)y+height}};
	return 0;
}

int window_method_damage(window_request*request){
	window_client*client=request->client;
	window_info info;
	area dirty;
	int r;
	if(unlikely(!client->win))RET(ENODEV);
	if(!client->staging.memfd)RET(EAGAIN);
	if((r=window_client_window_info_retry(client->win,&info))!=0)return r;
	if((r=window_request_area(request,&info,&dirty))!=0)return r;
	/* Damage comes from the current buffer: the one a resize replaced is done with. */
	window_client_staging_settled(client);
	uint64_t begin=cmdline_lookup("gfx2d_profile")>=0?timer_read_tick():0;
	uint32_t bo_id=0;
	r=window_arg_u32(request,"bo",&bo_id);
	if(!r&&bo_id){
		gfx_bo*bo=NULL;
		r=window_gfx2d_bo_ref(client,bo_id,&bo);
		if(!r){
			r=window_upload_bo_swap(client->win,bo,&dirty);
			gfx_bo_put(bo);
		}
	}else if(r==ENOENT||(!r&&!bo_id)){
		r=window_client_upload(client,&dirty);
	}
	if(begin){
		static uint64_t last;
		uint64_t end=timer_read_tick(),freq=timer_read_freq(),second=end/freq;
		if(__atomic_exchange_n(&last,second,__ATOMIC_RELAXED)!=second)
			log_info("window upload id=%u bytes=%zu nc=%u upload_us=%"FMT_U64" status=%d",
				client->window_id,(size_t)((dirty.d.x-dirty.s.x)*(dirty.d.y-dirty.s.y)*color_format_bytes(info.config.format)),
				file_mapping_uncached(client->staging.memfd)?1U:0U,(end-begin)*1000000U/freq,r);
	}
	return r;
}

int window_method_present(window_request*request){
	window_client*client=request->client;
	window_info info;
	uint64_t cookie=window_request_cookie(request);
	uint64_t generation=0;
	uint64_t predicted_frame=0;
	bool full=false;
	bool eink_reserved=false;
	area dirty;
	int r;
	if(unlikely(client->closing||client->closed))RET(ENODEV);
	if((r=window_arg_bool(request,"full",&full))&&r!=ENOENT)return r;
	if(unlikely(!client->win))RET(ENODEV);
	if(!client->staging.memfd)RET(EAGAIN);
	eink_reserved=request->device->eink_capable;
	if(eink_reserved){
		if((r=window_client_window_info_retry(client->win,&info))!=0)return r;
		predicted_frame=info.frame+1;
		if((r=window_eink_present_begin(request->device,&full,cookie,client->bus,
			client->id,predicted_frame,&generation))!=0)return r;
		if((r=display_commit_begin(request->device->display,cookie,generation))!=0){
			window_eink_present_abort(request->device,cookie,generation);
			return r;
		}
		window_eink_present_submitted(request->device,cookie,generation,predicted_frame);
	}
	window_client_staging_settled(client);
	if(full){
		if(!eink_reserved&&(r=window_client_window_info_retry(client->win,&info))!=0)
			goto fail_eink;
		dirty=(area){{0,0},{info.config.width,info.config.height}};
		r=window_client_upload(client,&dirty);
		/* Composed only now that the buffer holds the client's frame. */
		if (!r && client->activity)
			r = window_set_content_pending_flush(client->win, false, false);
		if(!r){
			if(eink_reserved)r=window_compositor_commit_full(client->device->compositor);
			else r=window_present(client->win,&dirty);
		}
	}else{
		/*
		 * Present this window into the one scanout. window_compositor_commit
		 * restacks every surface and display_refresh's leftover fullscreen
		 * dirty; that is a full-scene present, not a window flip.
		 */
		screen*scr=window_surface_screen(client->win);
		if (client->activity) {
			r = window_set_content_pending_flush(client->win, false, false);
			if (r != 0)
				goto fail_eink;
		}
		if(scr&&screen_get_dirty(scr,&dirty))r=window_present(client->win,&dirty);
		else r=window_present(client->win,NULL);
	}
	if(r||(r=window_client_window_info_retry(client->win,&info))!=0)goto fail_eink;
	window_client_queue_event(client,WINDOW_EVENT_FRAME,0,cookie,info.frame);
	window_reply_uint(request,"frame",info.frame);
	if(eink_reserved)window_reply_uint(request,"generation",generation);
	if(eink_reserved)
		window_eink_present_submitted(request->device,cookie,generation,info.frame);
	return 0;
	fail_eink:
	if(eink_reserved)
		window_eink_present_abort(request->device,cookie,generation);
	return r;
}

int window_method_cancel_present(window_request*request){
	window_device*windowdev=request?request->device:NULL;
	uint64_t cookie=window_request_cookie(request);
	if(!windowdev||!request->client)return EACCES;
	mutex_lock_uninterruptible(&windowdev->eink_lock);
	if(!windowdev->eink_pending||windowdev->eink_pending_cookie!=cookie||
		windowdev->eink_pending_bus!=request->client->bus||
		windowdev->eink_pending_client_id!=request->client->id){
		mutex_unlock(&windowdev->eink_lock);
		return ENOENT;
	}
	display_commit_cancel(windowdev->display,windowdev->eink_pending_cookie,
		windowdev->eink_pending_generation);
	windowdev->eink_pending=false;
	windowdev->eink_pending_full=false;
	windowdev->eink_pending_frame=0;
	windowdev->eink_pending_cookie=0;
	windowdev->eink_pending_bus=0;
	windowdev->eink_pending_client_id=0;
	windowdev->eink_pending_generation=0;
	mutex_unlock(&windowdev->eink_lock);
	return 0;
}

int window_method_set_title(window_request*request){
	window_client*client=request->client;
	char title[WINDOW_TITLE_MAX];
	int r;
	if((r=window_arg_require(window_arg_string(request,"title",title,sizeof(title)))))return r;
	/* A role is the trust root for system chrome; only its fixed titles fit. */
	if(client->role!=WINDOW_ROLE_NONE&&!window_role_call_authorized(request,client->role))return EACCES;
	if(client->role==WINDOW_ROLE_SHELL&&strcmp(title,"Desktop Shell")&&
		strcmp(title,"Handheld Overlay")&&strcmp(title,"Apps Launcher")&&
		strcmp(title,"Quick Settings")&&strcmp(title,"Session")&&
		strcmp(title,"Lock Screen")&&strcmp(title,"Boot Menu")&&
		strcmp(title,"FPS Counter"))return EACCES;
	if(client->role==WINDOW_ROLE_IME&&strcmp(title,"System IME"))return EACCES;
	strlcpy(client->title,title,sizeof(client->title));
	if(client->has_window)window_device_manager_notify(client,WINDOW_EVENT_MANAGER_CHANGED);
	return 0;
}

/*
 * The shell takes keys only while its own screen is in front; no other window
 * may change this. With take it has the focus too, for a lock screen that no
 * manager gives it.
 */
int window_method_set_keyboard_focusable(window_request*request){
	window_client*client=request->client;
	bool focusable,take=false,changed;
	int r;
	if((r=window_client_require_owner(request)))return r;
	if(client->role!=WINDOW_ROLE_SHELL||!window_role_call_authorized(request,client->role))return EPERM;
	if((r=window_arg_require(window_arg_bool(request,"focusable",&focusable))))return r;
	if((r=window_arg_bool(request,"take",&take))&&r!=ENOENT)return r;
	if(take&&!focusable)return EINVAL;
	if(!client->win||!client->device->seat)RET(ENODEV);
	r=window_seat_set_keyboard_focusable(client->device->seat,client->win,focusable,&changed);
	if(!r&&take)r=window_seat_set_keyboard_focus(client->device->seat,client->win);
	if(!r&&(changed||take))window_device_manager_notify(client,WINDOW_EVENT_MANAGER_CHANGED);
	return r;
}

int window_method_set_gesture_exclusion(window_request*request){
	window_client*client=request->client;
	window_info info;
	const void*blob=NULL;
	size_t length=0,count;
	uint32_t schema;
	uint64_t expected_epoch,expected;
	int r;
	screen_info output_info={0};
	screen*output=NULL;
	if((r=window_client_require_owner(request)))return r;
	if((r=window_arg_require(window_arg_u32(request,"schema",&schema)))||schema!=1)return r?:EINVAL;
	if((r=window_arg_require(window_arg_uint(request,"expectedRevision",UINT64_MAX,&expected))))return r;
	if((r=window_arg_require(window_arg_uint(request,"expectedEpoch",UINT64_MAX,&expected_epoch))))return r;
	if(expected_epoch!=client->gesture_exclusion_epoch)return ESTALE;
	if(expected!=client->gesture_exclusion_revision)return ESTALE;
	if(!client->win)RET(ENODEV);
	if((r=window_arg_blob(request,"regions",&blob,&length))&&r!=ENOENT)return r;
	if(length%sizeof(window_gesture_exclusion)||
		length/sizeof(window_gesture_exclusion)>WINDOW_GESTURE_EXCLUSION_MAX)RET(EINVAL);
	if((r=window_client_window_info_retry(client->win,&info))!=0)return r;
	output=display_get_screen(client->device->display);
	if(!output||screen_get_info(output,&output_info)!=0){
		if(output)display_put_screen(output);
		return ENODEV;
	}
	display_put_screen(output);
	count=length/sizeof(window_gesture_exclusion);
	for(size_t index=0;index<count;index++){
		const window_gesture_exclusion*rect=&((const window_gesture_exclusion*)blob)[index];
		if(rect->x<0||rect->y<0||!rect->width||!rect->height||
			(uint64_t)rect->x>info.config.width||
			(uint64_t)rect->y>info.config.height||
			rect->width>info.config.width-(uint64_t)rect->x||
			rect->height>info.config.height-(uint64_t)rect->y)RET(EINVAL);
	}
	memset(client->gesture_exclusions,0,sizeof(client->gesture_exclusions));
	if(length)memcpy(client->gesture_exclusions,blob,length);
	client->gesture_exclusion_count=count;
	window_client_update_effective(client,&info);
	client->gesture_exclusion_revision++;
	if(!client->gesture_exclusion_revision)client->gesture_exclusion_revision++;
	window_reply_key(request,"GestureExclusion");
	ipcbus_write_map_begin(&request->reply);
	window_reply_uint(request,"schema",1);
	window_reply_uint(request,"epoch",client->gesture_exclusion_epoch);
	window_reply_uint(request,"revision",client->gesture_exclusion_revision);
	window_reply_blob(request,"requestedRects",client->gesture_exclusions,
		client->gesture_exclusion_count*sizeof(client->gesture_exclusions[0]));
	window_reply_blob(request,"effectiveRects",client->gesture_exclusion_effective,
		client->gesture_exclusion_effective_count*sizeof(client->gesture_exclusion_effective[0]));
	ipcbus_write_map_end(&request->reply);
	window_device_manager_notify(client,WINDOW_EVENT_MANAGER_CHANGED);
	return 0;
}

static void window_navigation_reply(window_request*request,const window_client*client){
	window_reply_key(request,"Navigation");
	ipcbus_write_map_begin(&request->reply);
	window_reply_uint(request,"schema",1);
	window_reply_uint(request,"epoch",client->navigation_epoch);
	window_reply_uint(request,"revision",client->navigation_revision);
	window_reply_string(request,"mode",client->navigation_immersive?"gestures":"buttons");
	window_reply_bool(request,"immersive",client->navigation_immersive);
	window_reply_bool(request,"handleVisible",client->navigation_handle_visible);
	window_reply_bool(request,"backHandler",client->navigation_back_handler);
	ipcbus_write_map_end(&request->reply);
}

int window_method_set_navigation(window_request*request){
	window_client*client=request->client;
	uint32_t schema;
	uint64_t expected_epoch,expected;
	bool immersive,handle_visible,back_handler;
	int r;
	if((r=window_client_require_owner(request)))return r;
	if((r=window_arg_require(window_arg_u32(request,"schema",&schema)))||schema!=1)return r?:EINVAL;
	if((r=window_arg_require(window_arg_uint(request,"expectedRevision",UINT64_MAX,&expected))))return r;
	if((r=window_arg_require(window_arg_uint(request,"expectedEpoch",UINT64_MAX,&expected_epoch))))return r;
	if(expected_epoch!=client->navigation_epoch)return ESTALE;
	if((r=window_arg_require(window_arg_bool(request,"immersive",&immersive)))||
		(r=window_arg_require(window_arg_bool(request,"handleVisible",&handle_visible)))||
		(r=window_arg_require(window_arg_bool(request,"backHandler",&back_handler))))return r;
	if(expected!=client->navigation_revision)return ESTALE;
	if(!client->win)return ENODEV;
	client->navigation_immersive=immersive;
	client->navigation_handle_visible=handle_visible;
	client->navigation_back_handler=back_handler;
	client->navigation_revision++;
	if(!client->navigation_revision)client->navigation_revision++;
	window_navigation_reply(request,client);
	window_device_manager_notify(client,WINDOW_EVENT_MANAGER_CHANGED);
	return 0;
}

int window_method_keep_open(window_request*request){
	int r;
	if((r=window_client_require_owner(request)))return r;
	if(!request->client->win)return ENODEV;
	__atomic_store_n(&request->client->close_requested,0,__ATOMIC_RELEASE);
	return 0;
}

int window_method_complete_back(window_request*request){
	window_client*client=request->client;
	window_seat_state seat={.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	uint32_t schema;
	uint64_t expected_epoch,gesture,revision;
	bool consumed;
	window_client*manager=NULL;
	uintn_t flags;
	struct window_event event={0};
	int r;
	if((r=window_client_require_owner(request)))return r;
	if((r=window_arg_require(window_arg_u32(request,"schema",&schema)))||schema!=1)return r?:EINVAL;
	if((r=window_arg_require(window_arg_uint(request,"gesture",UINT64_MAX,&gesture)))||
		(r=window_arg_require(window_arg_uint(request,"revision",UINT64_MAX,&revision)))||
		(r=window_arg_require(window_arg_uint(request,"expectedEpoch",UINT64_MAX,&expected_epoch)))||
		(r=window_arg_require(window_arg_bool(request,"consumed",&consumed))))return r;
	if(expected_epoch!=client->navigation_epoch)return ESTALE;
	if(!client->win||!client->device->seat||
		window_seat_get_state(client->device->seat,&seat)!=0||
		seat.keyboard_focus_id!=client->window_id)return EPERM;
	if(!client->back_pending||client->back_gesture!=gesture||client->back_revision!=revision)return ESTALE;
	client->back_pending=false;
	client->navigation_revision++;
	if(!client->navigation_revision)client->navigation_revision++;
	window_reply_bool(request,"accepted",true);
	flags=spinlock_lock_irqsave(&client->device->clients_lock);
	if(client->device->manager&&window_client_get_locked(client->device->manager))
		manager=client->device->manager;
	spinlock_unlock_irqrestore(&client->device->clients_lock,flags);
	if(!manager)return ENODEV;
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_GESTURE,
		.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
		.window_id=client->window_id,
		.gesture={.gesture=gesture,.revision=revision,
			.edge=client->back_edge,
			.action=WINDOW_GESTURE_ACTION_COMPLETE,.consumed=consumed},
	};
	if(!window_client_queue_event_data_checked(manager,&event))r=EOVERFLOW;
	window_client_put(manager);
	return r;
}

int window_method_set_desktop(window_request*request){
	window_client*client=request->client;
	window_desktop*desktop=NULL;
	uint32_t id;
	int r;
	if((r=window_arg_require(window_arg_u32(request,"desktop",&id))))return r;
	if(!client->win)RET(ENODEV);
	if((r=window_find_desktop(client->device,id,&desktop))!=0)return r;
	r=window_set_desktop(client->win,desktop);
	window_desktop_put(desktop);
	if(!r)window_device_manager_notify(client,WINDOW_EVENT_MANAGER_CHANGED);
	return r;
}

static int window_reply_desktop(window_request*request,window_desktop*desktop){
	window_desktop_info info;
	int r;
	if((r=window_desktop_get_info(desktop,&info))!=0)return r;
	window_reply_uint(request,"id",info.id);
	window_reply_uint(request,"windows",info.window_count);
	window_reply_uint(request,"generation",info.generation);
	window_reply_bool(request,"active",info.active);
	return 0;
}

int window_method_desktop_create(window_request*request){
	window_desktop*desktop=NULL;
	uint32_t id=WINDOW_UAPI_ID_AUTO;
	int r;
	if((r=window_arg_u32(request,"id",&id))&&r!=ENOENT)return r;
	if((r=window_desktop_create(
		request->device->compositor,id==WINDOW_UAPI_ID_AUTO?WINDOW_DESKTOP_ID_AUTO:id,&desktop
	))!=0)return r;
	r=window_reply_desktop(request,desktop);
	window_desktop_put(desktop);
	if(!r)window_device_manager_scene_changed(request->device);
	return r;
}

int window_method_desktop_destroy(window_request*request){
	window_desktop*desktop=NULL;
	int r;
	if((r=window_request_desktop(request,&desktop))!=0)return r;
	/* The desktop's reference goes with it. */
	if((r=window_desktop_destroy(desktop))!=0){
		window_desktop_put(desktop);
		return r;
	}
	window_device_manager_scene_changed(request->device);
	return 0;
}

int window_method_desktop_get(window_request*request){
	window_desktop*desktop=NULL;
	int r;
	if((r=window_request_desktop(request,&desktop))!=0)return r;
	r=window_reply_desktop(request,desktop);
	window_desktop_put(desktop);
	return r;
}

int window_method_desktop_activate(window_request*request){
	window_desktop*desktop=NULL;
	int r;
	if((r=window_request_desktop(request,&desktop))!=0)return r;
	r=window_desktop_activate(desktop);
	window_desktop_put(desktop);
	if(!r)window_device_manager_scene_changed(request->device);
	return r;
}

int window_method_boot_logo(window_request*request){
	bool reveal=false,exit=false,done=false;
	int64_t x=0,y=0;
	uint32_t size=0;
	int r;
	if(((r=window_arg_bool(request,"reveal",&reveal))&&r!=ENOENT)||
		((r=window_arg_bool(request,"exit",&exit))&&r!=ENOENT)||
		((r=window_arg_bool(request,"done",&done))&&r!=ENOENT)||
		((r=window_arg_int(request,"x",&x))&&r!=ENOENT)||
		((r=window_arg_int(request,"y",&y))&&r!=ENOENT)||
		((r=window_arg_u32(request,"size",&size))&&r!=ENOENT))return r;
	r=0;
	if(reveal)r=bootlogo_reveal();
	if(!r&&exit)r=bootlogo_exit(x,y,size);
	if(!r&&done)bootlogo_done();
	return r;
}

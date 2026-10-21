/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Privileged per-output window-manager operations and notifications.
 */

#define TAG "window-manager"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/kernel.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/seat.h>
#include<kernel/video/window.h>
#include"device-private.h"
#include"window-private.h"

_Static_assert(sizeof(struct window_ioctl_title)==72,"window title ABI");
_Static_assert(sizeof(struct window_ioctl_manager)==48,"window manager ABI");
_Static_assert(sizeof(struct window_ioctl_window)==144,"window query ABI");
_Static_assert(sizeof(struct window_ioctl_manager_action)==64,"window manager action ABI");
_Static_assert(sizeof(struct window_ioctl_manager_snapshot)==96,"window manager snapshot ABI");
_Static_assert(sizeof(struct window_ioctl_manager_capture)==80,"window manager capture ABI");
_Static_assert(sizeof(struct window_event_manager)==96,"window manager event ABI");

static int window_manager_copy_from(
	mm_struct*mm,void*destination,uint64_t address,size_t size
){
	if(unlikely(!mm||!destination||!address))RET(EFAULT);
	if(unlikely(mm_copy_from_user(mm,destination,(uintn_t)address,size)!=0))RET(EFAULT);
	return 0;
}

static int window_manager_copy_to(
	mm_struct*mm,uint64_t address,const void*source,size_t size
){
	if(unlikely(!mm||!source||!address))RET(EFAULT);
	if(unlikely(mm_copy_to_user(mm,(uintn_t)address,source,size)!=0))RET(EFAULT);
	return 0;
}

bool window_file_event_get_locked(window_file*opened){
	if(unlikely(!opened||opened->closing||opened->closed))return false;
	__atomic_add_fetch(&opened->event_users,1U,__ATOMIC_ACQUIRE);
	return true;
}

void window_file_event_put(window_file*opened){
	if(unlikely(!opened))return;
	WARN_ON(!__atomic_load_n(&opened->event_users,__ATOMIC_RELAXED));
	__atomic_sub_fetch(&opened->event_users,1U,__ATOMIC_RELEASE);
}

static bool window_manager_is_owner_locked(window_file*opened){
	window_device*windowdev=opened?opened->device:NULL;
	return windowdev&&windowdev->manager==opened&&opened->manager&&
		opened->listed&&!opened->closing&&!opened->closed;
}

static int window_manager_require(window_file*opened){
	window_device*windowdev=opened?opened->device:NULL;
	uintn_t flags;
	bool manager;
	if(unlikely(!windowdev))RET(EBADF);
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	manager=window_manager_is_owner_locked(opened);
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	return manager?0:EPERM;
}

static void window_manager_fill_status(
	window_file*opened,struct window_ioctl_manager*status
){
	window_device*windowdev=opened->device;
	window_seat_state seat={.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	uintn_t flags;
	memzero(status,sizeof(*status));
	status->version=WINDOW_ABI_VERSION;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(window_manager_is_owner_locked(opened))status->flags|=WINDOW_MANAGER_CLAIMED;
	status->generation=windowdev->manager_generation;
	for(window_file*entry=windowdev->files;entry;entry=entry->next)
		if(entry->has_window&&!entry->closing)status->window_count++;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	status->focused_id=WINDOW_UAPI_ID_AUTO;
	if(windowdev->seat&&window_seat_get_state(windowdev->seat,&seat)==0){
		status->focused_id=seat.keyboard_focus_id;
		status->pointer_x=seat.pointer_x;
		status->pointer_y=seat.pointer_y;
		if(seat.pointer_placed)status->flags|=WINDOW_MANAGER_POINTER;
		if(seat.pointer_visible)status->flags|=WINDOW_MANAGER_POINTER_VISIBLE;
	}
}

int window_device_manager_snapshot(
	window_file*opened,uint32_t type,struct window_event*event
){
	struct window_ioctl_info info;
	window_seat_state seat={.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	if(unlikely(!opened||!event))RET(EINVAL);
	if((type!=WINDOW_EVENT_MANAGER_ADDED&&type!=WINDOW_EVENT_MANAGER_REMOVED&&
		type!=WINDOW_EVENT_MANAGER_CHANGED)||window_file_fill_info(opened,&info)!=0)RET(ENODEV);
	memzero(event,sizeof(*event));
	event->version=WINDOW_ABI_VERSION;
	event->type=type;
	event->flags=WINDOW_EVENT_HAS_TARGET;
	event->window_id=info.id;
	event->manager=(struct window_event_manager){
		.x=info.x,
		.y=info.y,
		.desktop_id=info.desktop_id,
		.owner_pid=opened->owner_pid,
		.width=info.width,
		.height=info.height,
		.z=info.z,
	};
	if(info.flags&WINDOW_CREATE_VISIBLE)event->manager.window_flags|=WINDOW_STATE_VISIBLE;
	if(opened->manager)event->manager.window_flags|=WINDOW_STATE_MANAGER;
	if(opened->device->seat&&window_seat_get_state(opened->device->seat,&seat)==0&&
		seat.keyboard_focus_id==info.id)event->manager.window_flags|=WINDOW_STATE_FOCUSED;
	strlcpy(event->manager.title,opened->title,sizeof(event->manager.title));
	return 0;
}

void window_device_manager_emit(
	window_device*windowdev,struct window_event*event
){
	window_file*manager=NULL;
	uintn_t flags;
	if(unlikely(!windowdev||!event))return;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	windowdev->manager_generation++;
	if(unlikely(!windowdev->manager_generation))windowdev->manager_generation++;
	event->manager.generation=windowdev->manager_generation;
	if(window_manager_is_owner_locked(windowdev->manager)&&
		window_file_event_get_locked(windowdev->manager))manager=windowdev->manager;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	if(manager){
		window_file_queue_event_data(manager,event);
		window_file_event_put(manager);
	}
}

void window_device_manager_notify(window_file*opened,uint32_t type){
	struct window_event event;
	if(window_device_manager_snapshot(opened,type,&event)==0)
		window_device_manager_emit(opened->device,&event);
	else if(opened&&opened->device)window_device_manager_scene_changed(opened->device);
}

void window_device_manager_scene_changed(window_device*windowdev){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_MANAGER_CHANGED,
		.window_id=WINDOW_UAPI_ID_AUTO,
	};
	window_device_manager_emit(windowdev,&event);
}

static int window_manager_claim(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_manager request;
	window_device*windowdev=opened->device;
	uintn_t flags;
	int r;
	if((r=window_manager_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.generation||
		request.window_count||request.focused_id||request.reserved0||
		request.pointer_x||request.pointer_y)RET(EINVAL);
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(windowdev->manager&&windowdev->manager!=opened)r=EBUSY;
	else{
		windowdev->manager=opened;
		opened->manager=true;
		r=0;
	}
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	if(r)return r;
	window_manager_fill_status(opened,&request);
	return window_manager_copy_to(mm,value,&request,sizeof(request));
}

static int window_manager_release(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_manager request;
	window_device*windowdev=opened->device;
	uintn_t flags;
	int r;
	if((r=window_manager_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.generation||
		request.window_count||request.focused_id||request.reserved0||
		request.pointer_x||request.pointer_y)RET(EINVAL);
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(!window_manager_is_owner_locked(opened))r=EPERM;
	else{
		windowdev->manager=NULL;
		opened->manager=false;
		r=0;
	}
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	/* A manager that leaves mid-drag must not strand a deferred rectangle. */
	if(!r)window_discard_deferred(windowdev->compositor);
	return r;
}

static int window_manager_status(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_manager status;
	CHKRET(window_manager_require(opened));
	window_manager_fill_status(opened,&status);
	return window_manager_copy_to(mm,value,&status,sizeof(status));
}

static int window_manager_get_target(
	window_file*opened,uint32_t id,uint64_t generation,
	window_file**result,uint64_t*scene_generation,uint32_t*actual_index
){
	window_device*windowdev=opened->device;
	window_file*target=NULL;
	uint32_t current=0;
	uintn_t flags;
	int r=0;
	if(result)*result=NULL;
	if(scene_generation)*scene_generation=0;
	if(actual_index)*actual_index=0;
	if(unlikely(!result))RET(EINVAL);
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(!window_manager_is_owner_locked(opened))r=EPERM;
	else if(generation&&generation!=windowdev->manager_generation)r=EAGAIN;
	else for(window_file*entry=windowdev->files;entry;entry=entry->next){
		if(!entry->has_window||entry->closing)continue;
		if(entry->window_id==id){target=entry;break;}
		current++;
	}
	if(!r&&!target)r=ENOENT;
	if(!r&&!window_file_event_get_locked(target))r=ENOENT,target=NULL;
	if(scene_generation)*scene_generation=windowdev->manager_generation;
	if(actual_index)*actual_index=current;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	if(r)return r;
	*result=target;
	return 0;
}

static int window_manager_get_index(
	window_file*opened,uint32_t index,uint64_t generation,
	window_file**result,uint64_t*scene_generation,uint32_t*actual_index
){
	window_device*windowdev=opened->device;
	window_file*target=NULL;
	uint32_t current=0;
	uintn_t flags;
	int r=0;
	if(result)*result=NULL;
	if(unlikely(!result||!scene_generation||!actual_index))RET(EINVAL);
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(!window_manager_is_owner_locked(opened))r=EPERM;
	else if(generation&&generation!=windowdev->manager_generation)r=EAGAIN;
	else for(window_file*entry=windowdev->files;entry;entry=entry->next){
		if(!entry->has_window||entry->closing)continue;
		if(current==index){target=entry;break;}
		current++;
	}
	if(!r&&!target)r=ENOENT;
	if(!r&&!window_file_event_get_locked(target))r=ENOENT,target=NULL;
	*scene_generation=windowdev->manager_generation;
	*actual_index=current;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	if(r)return r;
	*result=target;
	return 0;
}

static int window_manager_revalidate(
	window_file*opened,window_file*target,uint64_t generation
){
	window_device*windowdev=opened->device;
	uintn_t flags;
	int r=0;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	if(!window_manager_is_owner_locked(opened))r=EPERM;
	else if(generation!=windowdev->manager_generation)r=EAGAIN;
	else if(target->closing||!target->has_window)r=ENOENT;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	return r;
}

static int window_manager_fill_window(
	window_file*opened,window_file*target,uint32_t index,
	uint64_t generation,struct window_ioctl_window*result
){
	struct window_ioctl_info info;
	window_seat_state seat={.keyboard_focus_id=WINDOW_UAPI_ID_AUTO};
	int r;
	if((r=window_manager_revalidate(opened,target,generation))!=0)return r;
	if((r=window_file_fill_info(target,&info))!=0)return r;
	*result=(struct window_ioctl_window){
		.version=WINDOW_ABI_VERSION,
		.index=index,
		.id=info.id,
		.desktop_id=info.desktop_id,
		.owner_pid=target->owner_pid,
		.width=info.width,
		.height=info.height,
		.x=info.x,
		.y=info.y,
		.z=info.z,
		.border_width=info.border_width,
		.format=info.format,
		.opacity=info.opacity,
		.generation=generation,
		.frame=info.frame,
	};
	if(info.flags&WINDOW_CREATE_VISIBLE)result->flags|=WINDOW_STATE_VISIBLE;
	if(target->manager)result->flags|=WINDOW_STATE_MANAGER;
	if(opened->device->seat&&window_seat_get_state(opened->device->seat,&seat)==0&&
		seat.keyboard_focus_id==info.id)result->flags|=WINDOW_STATE_FOCUSED;
	strlcpy(result->title,target->title,sizeof(result->title));
	return 0;
}

static int window_manager_window(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_window request;
	window_file*target=NULL;
	uint64_t generation=0;
	uint32_t index=0;
	bool locked=false;
	int r;
	if((r=window_manager_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||(request.flags&~WINDOW_QUERY_BY_ID))RET(EINVAL);
	if(request.flags&WINDOW_QUERY_BY_ID){
		if((r=window_manager_get_target(
			opened,request.id,request.generation,&target,&generation,&index
		))!=0)return r;
	}else if((r=window_manager_get_index(
		opened,request.index,request.generation,&target,&generation,&index
	))!=0)return r;
	if(target!=opened){
		if((r=mutex_lock(&target->control_lock))!=0)goto out;
		locked=true;
	}
	r=window_manager_fill_window(opened,target,index,generation,&request);
	if(!r)r=window_manager_copy_to(mm,value,&request,sizeof(request));
	if(locked)mutex_unlock(&target->control_lock);
out:
	window_file_event_put(target);
	return r;
}

static int window_manager_activate(
	window_file*target,const struct window_ioctl_manager_action*request
){
	window_desktop*desktop;
	int r=0;
	if(request->value&~WINDOW_MANAGER_ACTIVATE_DESKTOP)RET(EINVAL);
	if(request->value&WINDOW_MANAGER_ACTIVATE_DESKTOP){
		if(unlikely(!(desktop=window_get_desktop(target->win))))RET(ENODEV);
		r=window_desktop_activate(desktop);
		window_desktop_put(desktop);
	}
	if(!r)r=window_raise(target->win);
	if(!r)r=window_seat_set_keyboard_focus(target->device->seat,target->win);
	return r;
}

static int window_manager_set_desktop(window_file*target,uint32_t id){
	window_desktop*desktop=NULL;
	int r;
	if(id==WINDOW_UAPI_DESKTOP_ACTIVE)
		r=window_compositor_active_desktop(target->device->compositor,&desktop);
	else r=window_compositor_find_desktop(target->device->compositor,id,&desktop);
	if(!r)r=window_set_desktop(target->win,desktop);
	if(desktop)window_desktop_put(desktop);
	return r;
}

static color window_manager_color(uint32_t value){
	return color_gen_argb(
		(uint8_t)(value>>24),(uint8_t)(value>>16),
		(uint8_t)(value>>8),(uint8_t)value
	);
}

static int window_manager_perform(
	window_file*target,const struct window_ioctl_manager_action*request
){
	struct window_ioctl_resize resize={
		.version=WINDOW_ABI_VERSION,
		.width=request->width,
		.height=request->height,
		.cookie=request->cookie,
	};
	int r;
	switch(request->action){
		case WINDOW_MANAGER_ACTIVATE:
			if(request->x||request->y||request->width||request->height)RET(EINVAL);
			return window_manager_activate(target,request);
		case WINDOW_MANAGER_MOVE:
			if((request->value&~WINDOW_MANAGER_MOVE_DEFER)||
				request->width||request->height)RET(EINVAL);
			r=window_move_deferred(
				target->win,request->x,request->y,
				(request->value&WINDOW_MANAGER_MOVE_DEFER)!=0
			);
			if(!r&&!window_ignores_input(target->win))
				r=window_file_queue_configure(target,request->cookie,0);
			return r;
		case WINDOW_MANAGER_RESIZE:
			if(request->value||request->x||request->y||!request->width||!request->height)RET(EINVAL);
			return window_file_resize(target,&resize);
		case WINDOW_MANAGER_SET_DESKTOP:
			if(request->x||request->y||request->width||request->height)RET(EINVAL);
			return window_manager_set_desktop(target,request->value);
		case WINDOW_MANAGER_RAISE:
			if(request->value||request->x||request->y||request->width||request->height)RET(EINVAL);
			return window_raise(target->win);
		case WINDOW_MANAGER_LOWER:
			if(request->value||request->x||request->y||request->width||request->height)RET(EINVAL);
			return window_lower(target->win);
		case WINDOW_MANAGER_SET_VISIBLE:
			if(request->value>1||request->x||request->y||request->width||request->height)RET(EINVAL);
			return window_set_visible(target->win,request->value!=0);
		case WINDOW_MANAGER_CLOSE:
			if(request->value||request->x||request->y||request->width||request->height||request->cookie)RET(EINVAL);
			return window_file_destroy_surface(target,true);
		case WINDOW_MANAGER_INJECT_KEY:
			if(request->width||request->height||request->y)RET(EINVAL);
			if(request->x!=0&&request->x!=1)RET(EINVAL);
			if(!target->device||!target->device->seat)RET(ENODEV);
			return window_seat_inject_key(
				target->device->seat,request->value,request->x!=0
			);
		case WINDOW_MANAGER_SET_BORDER:
			if(request->x||request->y||request->height)RET(EINVAL);
			r=window_set_border(
				target->win,request->width,window_manager_color(request->value)
			);
			if(!r)r=window_file_queue_configure(target,request->cookie,0);
			return r;
		default:RET(EINVAL);
	}
}

static int window_manager_action(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_manager_action request;
	struct window_event event;
	window_file*target=NULL;
	bool locked=false;
	int r;
	if((r=window_manager_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.reserved[0]||request.reserved[1])RET(EINVAL);
	if((r=window_manager_get_target(
		opened,request.id,0,&target,NULL,NULL
	))!=0)return r;
	if(target!=opened){
		if((r=mutex_lock(&target->control_lock))!=0)goto out;
		locked=true;
	}
	if(target->closing||!target->has_window||!target->win)r=ENOENT;
	else{
		window_info before,after;
		bool have_before=window_get_info(target->win,&before)==0;
		r=window_manager_perform(target,&request);
		if(!r&&request.action!=WINDOW_MANAGER_CLOSE&&
			request.action!=WINDOW_MANAGER_INJECT_KEY&&
			!window_ignores_input(target->win)){
			bool changed=true;
			if(have_before&&window_get_info(target->win,&after)==0)
				changed=before.config.x!=after.config.x||before.config.y!=after.config.y||
					before.config.width!=after.config.width||
					before.config.height!=after.config.height||
					before.config.border_width!=after.config.border_width||
					before.config.border_color.value!=after.config.border_color.value||
					before.config.visible!=after.config.visible||
					before.config.opacity!=after.config.opacity||
					before.z!=after.z;
			if(changed&&window_device_manager_snapshot(
				target,WINDOW_EVENT_MANAGER_CHANGED,&event
			)==0){
				event.cookie=request.cookie;
				window_device_manager_emit(target->device,&event);
			}
		}
	}
	if(locked)mutex_unlock(&target->control_lock);
out:
	window_file_event_put(target);
	return r;
}

static int window_manager_format(uint32_t value,color_format*format){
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

static int window_manager_snapshot(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_manager_snapshot request;
	window_file*target=NULL;
	color_format format;
	void*buffer=NULL;
	uint64_t generation=0,frame=0;
	size_t bytes,stride,size;
	bool locked=false;
	int r;
	if((r=window_manager_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.reserved0||
		request.copied||request.frame||request.reserved[0]||request.reserved[1]||request.reserved[2]||
		!request.id||request.id==WINDOW_UAPI_ID_AUTO||!request.width||!request.height||!request.data)RET(EINVAL);
	if(request.width>WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH||
		request.height>WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT||
		(uint64_t)request.width*request.height>WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS)RET(E2BIG);
	CHKRET(window_manager_require(opened));
	CHKRET(window_manager_format(request.format,&format));
	bytes=color_format_bytes(format);
	if(!bytes||request.width>SIZE_MAX/bytes)RET(EOVERFLOW);
	stride=(size_t)request.width*bytes;
	if(request.height>SIZE_MAX/stride)RET(EOVERFLOW);
	size=(size_t)request.height*stride;
	if(request.capacity<size)RET(ENOSPC);
	if(!(buffer=malloc(size)))RET(ENOMEM);
	if((r=window_manager_get_target(
		opened,request.id,request.generation,&target,&generation,NULL
	))!=0)goto out;
	if(target!=opened){
		if((r=mutex_lock(&target->control_lock))!=0)goto out_target;
		locked=true;
	}
	if(target->closing||!target->has_window||!target->win)r=ENOENT;
	else r=window_surface_snapshot(
		target->win,buffer,size,request.width,request.height,
		stride,format,&frame
	);
	if(!r&&(r=window_manager_copy_to(mm,request.data,buffer,size))==0){
		request.stride=(uint32_t)stride;
		request.copied=size;
		request.frame=frame;
		request.generation=generation;
		r=window_manager_copy_to(mm,value,&request,sizeof(request));
	}
	if(locked)mutex_unlock(&target->control_lock);
out_target:
	window_file_event_put(target);
out:
	free(buffer);
	return r;
}

static int window_manager_capture(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_manager_capture request;
	color_format format;
	screen*output;
	void*buffer;
	size_t bytes,width,height,stride,size;
	int r;
	if((r=window_manager_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.copied||
		request.reserved[0]||request.reserved[1]||request.reserved[2]||request.reserved[3])RET(EINVAL);
	CHKRET(window_manager_require(opened));
	CHKRET(window_manager_format(request.format,&format));
	if(!(output=display_get_screen(opened->device->display)))RET(ENODEV);
	width=output->width,height=output->height;
	display_put_screen(output);
	bytes=color_format_bytes(format);
	if(!bytes||!width||!height||width>UINT32_MAX/bytes||height>UINT32_MAX)RET(EOVERFLOW);
	stride=width*bytes;
	if(height>SIZE_MAX/stride)RET(EOVERFLOW);
	size=height*stride;
	request.width=(uint32_t)width;
	request.height=(uint32_t)height;
	request.stride=(uint32_t)stride;
	if(request.data){
		if(request.capacity<size)RET(ENOSPC);
		if(!(buffer=malloc(size)))RET(ENOMEM);
		r=display_capture(opened->device->display,buffer,size,width,height,stride,format);
		if(!r)r=window_manager_copy_to(mm,request.data,buffer,size);
		free(buffer);
		if(r)RET(r);
		request.copied=size;
	}
	return window_manager_copy_to(mm,value,&request,sizeof(request));
}

static int window_manager_set_title(
	window_file*opened,uint64_t value,mm_struct*mm
){
	struct window_ioctl_title request;
	int r;
	if((r=window_manager_copy_from(mm,&request,value,sizeof(request)))!=0)return r;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||
		!memchr(request.title,0,sizeof(request.title)))RET(EINVAL);
	strlcpy(opened->title,request.title,sizeof(opened->title));
	if(opened->has_window)window_device_manager_notify(opened,WINDOW_EVENT_MANAGER_CHANGED);
	return 0;
}

int window_device_manager_ioctl(
	window_file*opened,uint64_t action,uint64_t value,mm_struct*mm
){
	if(unlikely(!opened||!mm))RET(EBADF);
	switch(action){
		case WINDOW_IOC_SET_TITLE:return window_manager_set_title(opened,value,mm);
		case WINDOW_IOC_MANAGER_CLAIM:return window_manager_claim(opened,value,mm);
		case WINDOW_IOC_MANAGER_RELEASE:return window_manager_release(opened,value,mm);
		case WINDOW_IOC_MANAGER_STATUS:return window_manager_status(opened,value,mm);
		case WINDOW_IOC_MANAGER_WINDOW:return window_manager_window(opened,value,mm);
		case WINDOW_IOC_MANAGER_ACTION:return window_manager_action(opened,value,mm);
		case WINDOW_IOC_MANAGER_SNAPSHOT:return window_manager_snapshot(opened,value,mm);
		case WINDOW_IOC_MANAGER_CAPTURE:return window_manager_capture(opened,value,mm);
		default:RET(ENOTTY);
	}
}

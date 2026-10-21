/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Per-display window character devices and per-open event queues.
 */

#define TAG "window-device"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<platform.h>
#include<sys/stat.h>
#include<sys/window.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/vma.h>
#include<kernel/task/poll.h>
#include<kernel/task/task.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>
#include"device-private.h"
#include"seat-private.h"

_Static_assert(sizeof(struct window_event)==128,"window event ABI");
_Static_assert(sizeof(struct window_event_input)==96,"window input event ABI");
/* locks took the padding before target_frame; every other field kept its offset. */
_Static_assert(offsetof(struct window_event_input,locks)==76,"window input event lock state");
_Static_assert(offsetof(struct window_event_input,target_frame)==80,"window input event ABI");
_Static_assert(sizeof(struct window_event_manager)==96,"window manager event ABI");

bool window_file_mapping_matches(const file*fo,const void*data){
	return fo&&fo->ops==&window_device_fops&&fo->private==data;
}

static bool window_event_same_source(
	const struct window_event*previous,const struct window_event*event
){
	uint32_t source_flags=WINDOW_EVENT_HAS_SOURCE;
	if((previous->flags&source_flags)!=(event->flags&source_flags))return false;
	if(!(event->flags&source_flags))return true;
	return previous->input.source_kind==event->input.source_kind&&
		previous->input.source_bustype==event->input.source_bustype&&
		previous->input.source_vendor==event->input.source_vendor&&
		previous->input.source_product==event->input.source_product&&
		previous->input.source_version==event->input.source_version;
}

static bool window_event_should_replace(
	const struct window_event*previous,const struct window_event*event
){
	if(previous->type!=event->type)return false;
	if(event->type==WINDOW_EVENT_POINTER_MOTION||event->type==WINDOW_EVENT_POINTER_ENTER)return true;
	if(event->type!=WINDOW_EVENT_TOUCH_MOTION)return false;
	return previous->window_id==event->window_id&&
		previous->input.slot==event->input.slot&&
		window_event_same_source(previous,event);
}

void window_file_queue_event_data(
	window_file*opened,const struct window_event*source
){
	struct window_event event;
	unsigned index;
	if(unlikely(!opened||!source))return;
	event=*source;
	spinlock_lock(&opened->event_lock);
	if(unlikely(opened->closed)){
		spinlock_unlock(&opened->event_lock);
		return;
	}
	event.serial=++opened->next_serial;
	if(opened->event_count){
		unsigned last=(opened->event_tail+opened->event_count-1U)%WINDOW_EVENT_QUEUE_SIZE;
		if(window_event_should_replace(&opened->events[last],&event)){
			opened->events[last]=event;
			spinlock_unlock(&opened->event_lock);
			(void)wait_queue_wake_all(&opened->event_wait);
			return;
		}
	}
	if(unlikely(opened->event_count==WINDOW_EVENT_QUEUE_SIZE)){
		opened->event_tail=(opened->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE;
		opened->event_count--;
		opened->event_overflow=true;
	}
	if(opened->event_overflow){
		event.flags|=WINDOW_EVENT_OVERFLOW;
		opened->event_overflow=false;
	}
	index=(opened->event_tail+opened->event_count)%WINDOW_EVENT_QUEUE_SIZE;
	opened->events[index]=event;
	opened->event_count++;
	spinlock_unlock(&opened->event_lock);
	(void)wait_queue_wake_all(&opened->event_wait);
}

void window_file_queue_event(
	window_file*opened,uint32_t type,uint32_t flags,uint64_t cookie,uint64_t frame
){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.flags=flags,
		.window_id=opened?opened->window_id:WINDOW_UAPI_ID_AUTO,
		.cookie=cookie,
		.frame=frame,
	};
	struct window_ioctl_info info;
	if(unlikely(!opened))return;
	if(type==WINDOW_EVENT_CONFIGURE&&window_file_fill_info(opened,&info)==0){
		event.window_id=info.id;
		event.x=info.x,event.y=info.y;
		event.width=info.width,event.height=info.height;
		event.frame=info.frame;
	}
	window_file_queue_event_data(opened,&event);
}

void window_file_bind_surface(window_file*opened,uint32_t id){
	window_device*windowdev=opened?opened->device:NULL;
	uintn_t flags;
	if(unlikely(!windowdev))return;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	opened->window_id=id;
	opened->has_window=true;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
}

void window_file_unbind_surface(window_file*opened){
	window_device*windowdev=opened?opened->device:NULL;
	uintn_t flags;
	if(unlikely(!windowdev))return;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	opened->has_window=false;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
}

void window_file_release_orphan(window_file*opened){
	void*orphan;
	uintn_t flags;
	if(unlikely(!opened))return;
	flags=spinlock_lock_irqsave(&opened->mapping_lock);
	orphan=opened->orphan;
	opened->orphan=NULL,opened->orphan_size=0;
	spinlock_unlock_irqrestore(&opened->mapping_lock,flags);
	if(!orphan)return;
	(void)mm_invalidate_file_mappings(window_file_mapping_matches,opened);
	vfree(orphan);
}

int window_file_destroy_surface(window_file*opened,bool event){
	struct window_event manager_event;
	void*staging=NULL;
	uintn_t flags;
	bool notify=false;
	int r=0;
	if(unlikely(!opened))RET(EINVAL);
	if(opened->win){
		notify=window_device_manager_snapshot(
			opened,WINDOW_EVENT_MANAGER_REMOVED,&manager_event
		)==0;
		window_file_unbind_surface(opened);
		do{
			r=window_destroy(opened->win);
			if(r==EBUSY&&sched_is_enabled())task_yield();
		}while(r==EBUSY&&sched_is_enabled());
		if(r&&r!=ENODEV){
			window_file_bind_surface(opened,opened->window_id);
			return r;
		}
		opened->win=NULL;
		window_device_accessibility_destroy(opened,event);
	}
	/*
	 * The manager may take the window away while its client is drawing into
	 * the mapping, which learns of it only from the event below. The pages
	 * keep the buffer until the client closes this file or makes another
	 * window, so its stores in between land nowhere instead of faulting.
	 */
	flags=spinlock_lock_irqsave(&opened->mapping_lock);
	staging=opened->staging;
	if(staging&&!opened->closing&&!opened->orphan){
		opened->orphan=staging,opened->orphan_size=opened->map_size;
		staging=NULL;
	}
	opened->staging=NULL;
	opened->buffer_size=opened->map_size=0;
	opened->width=opened->height=opened->stride=0;
	opened->format=FORMAT_NONE;
	spinlock_unlock_irqrestore(&opened->mapping_lock,flags);
	if(staging){
		(void)mm_invalidate_file_mappings(window_file_mapping_matches,opened);
		vfree(staging);
	}
	if(opened->closing)window_file_release_orphan(opened);
	if(notify)window_device_manager_emit(opened->device,&manager_event);
	if(event)window_file_queue_event(opened,WINDOW_EVENT_DESTROYED,0,0,0);
	return 0;
}

static void window_device_reap_retired(window_device*windowdev){
	window_file*opened;
	uintn_t flags;
	int r;
	if(unlikely(!windowdev))return;
	for(;;){
		flags=spinlock_lock_irqsave(&windowdev->files_lock);
		opened=windowdev->retired;
		if(opened)windowdev->retired=opened->next,opened->next=NULL;
		spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
		if(!opened)return;
		r=mutex_lock_uninterruptible(&opened->control_lock);
		if(!r){
			r=window_file_destroy_surface(opened,false);
			mutex_unlock(&opened->control_lock);
		}
		if(r){
			flags=spinlock_lock_irqsave(&windowdev->files_lock);
			opened->next=windowdev->retired;
			windowdev->retired=opened;
			spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
			return;
		}
		free(opened);
		(void)mutex_lock_uninterruptible(&windowdev->lock);
		WARN_ON(!windowdev->open_count);
		if(windowdev->open_count)windowdev->open_count--;
		mutex_unlock(&windowdev->lock);
	}
}

static int window_device_open(file*fo,void*data){
	window_device*windowdev=data;
	window_file*opened;
	task*current;
	uintn_t flags;
	int r;
	if(unlikely(!fo||!windowdev))RET(ENODEV);
	window_device_reap_retired(windowdev);
	if((r=mutex_lock(&windowdev->lock))!=0)return r;
	if(unlikely(!windowdev->registered||windowdev->unregistering||windowdev->teardown_complete))r=ENODEV;
	else{
		screen*output=display_get_screen(windowdev->display);
		if(!output)r=ENODEV;
		else{
			display_put_screen(output);
			windowdev->open_count++;
		}
	}
	mutex_unlock(&windowdev->lock);
	if(r)return r;
	if(unlikely(!(opened=zalloc(sizeof(*opened))))){
		(void)mutex_lock_uninterruptible(&windowdev->lock);
		WARN_ON(!windowdev->open_count);
		if(windowdev->open_count)windowdev->open_count--;
		mutex_unlock(&windowdev->lock);
		RET(ENOMEM);
	}
	mutex_init(&opened->control_lock,"window-control");
	spinlock_init(&opened->event_lock);
	spinlock_init(&opened->mapping_lock);
	opened->event_wait=wait_queue_initiator("window-event");
	opened->device=windowdev;
	opened->window_id=WINDOW_UAPI_ID_AUTO;
	current=task_current();
	opened->owner_pid=current?task_get_pid(current):0;
	strlcpy(opened->title,"application",sizeof(opened->title));
	fo->private=opened;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	opened->next=windowdev->files;
	windowdev->files=opened;
	opened->listed=true;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	return 0;
}

static int window_device_close(file*fo){
	window_file*opened=fo?fo->private:NULL;
	window_device*windowdev;
	window_file**entry;
	uintn_t flags;
	bool release=false;
	int r=0;
	if(unlikely(!opened))RET(EINVAL);
	windowdev=opened->device;
	flags=spinlock_lock_irqsave(&windowdev->files_lock);
	opened->closing=true;
	if(windowdev->manager==opened)windowdev->manager=NULL;
	opened->manager=false;
	for(entry=&windowdev->files;*entry&&*entry!=opened;entry=&(*entry)->next);
	if(*entry)*entry=opened->next;
	opened->next=NULL;
	opened->listed=false;
	opened->has_window=false;
	spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
	window_device_accessibility_release_owner(opened);
	window_device_accessibility_destroy(opened,true);
	window_device_clipboard_release_owner(opened);
	spinlock_lock(&opened->event_lock);
	opened->closed=true;
	spinlock_unlock(&opened->event_lock);
	(void)wait_queue_wake_all(&opened->event_wait);
	while(__atomic_load_n(&opened->event_users,__ATOMIC_ACQUIRE)){
		if(sched_is_enabled())task_yield();
		else cpu_relax();
	}
	if((r=mutex_lock_uninterruptible(&opened->control_lock))==0){
		r=window_file_destroy_surface(opened,false);
		mutex_unlock(&opened->control_lock);
	}
	fo->private=NULL;
	if(r){
		flags=spinlock_lock_irqsave(&windowdev->files_lock);
		opened->next=windowdev->retired;
		windowdev->retired=opened;
		spinlock_unlock_irqrestore(&windowdev->files_lock,flags);
		window_device_manager_scene_changed(windowdev);
		log_warn("deferred window close cleanup: %s",strerror(r));
		return r;
	}
	free(opened);
	if(windowdev){
		(void)mutex_lock_uninterruptible(&windowdev->lock);
		WARN_ON(!windowdev->open_count);
		if(windowdev->open_count)windowdev->open_count--;
		release=windowdev->teardown_complete&&!windowdev->open_count;
		mutex_unlock(&windowdev->lock);
		if(release)free(windowdev);
	}
	return r;
}

static int window_event_dequeue(file*fo,struct window_event*event){
	window_file*opened=fo?fo->private:NULL;
	int r;
	if(unlikely(!opened||!event))RET(EINVAL);
	spinlock_lock(&opened->event_lock);
	for(;;){
		if(opened->event_count)break;
		if(opened->closed){
			spinlock_unlock(&opened->event_lock);
			RET(ENODEV);
		}
		if(has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled()){
			spinlock_unlock(&opened->event_lock);
			RET(EAGAIN);
		}
		r=wait_queue_wait_guarded(&opened->event_wait,&opened->event_lock);
		if(r){
			spinlock_unlock(&opened->event_lock);
			return r;
		}
	}
	*event=opened->events[opened->event_tail];
	opened->event_tail=(opened->event_tail+1U)%WINDOW_EVENT_QUEUE_SIZE;
	opened->event_count--;
	spinlock_unlock(&opened->event_lock);
	return 0;
}

static int window_device_read(file*fo,void*buffer,size_t length,size_t*done){
	struct window_event event;
	int r;
	if(unlikely(!buffer||!done))RET(EINVAL);
	*done=0;
	if(unlikely(length<sizeof(event)))RET(EINVAL);
	if((r=window_event_dequeue(fo,&event))!=0)return r;
	memcpy(buffer,&event,sizeof(event));
	*done=sizeof(event);
	return 0;
}

static int window_device_read_user(
	file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*done
){
	struct window_event event;
	int r;
	if(unlikely(!mm||!buffer||!done))RET(EINVAL);
	*done=0;
	if(unlikely(length<sizeof(event)))RET(EINVAL);
	if((r=window_event_dequeue(fo,&event))!=0)return r;
	if(unlikely(mm_copy_to_user(mm,buffer,&event,sizeof(event))!=0))RET(EFAULT);
	*done=sizeof(event);
	return 0;
}

static uint32_t window_device_poll(file*fo,poll_table*table){
	window_file*opened=fo?fo->private:NULL;
	uint32_t mask=POLLOUT|POLLWRNORM;
	if(unlikely(!opened))return POLLNVAL;
	poll_wait_key(fo,&opened->event_wait,table,POLLIN|POLLRDNORM|POLLERR|POLLHUP);
	spinlock_lock(&opened->event_lock);
	if(opened->event_count)mask|=POLLIN|POLLRDNORM;
	if(opened->closed)mask|=POLLERR|POLLHUP;
	spinlock_unlock(&opened->event_lock);
	return mask;
}

static int window_device_map(
	file*fo,uintptr_t*address,off_t offset,size_t length,file_flag flag
){
	window_file*opened=fo?fo->private:NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!opened||!address))RET(EBADF);
	if(unlikely(flag!=FILE_READ&&flag!=FILE_WRITE))RET(EINVAL);
	flags=spinlock_lock_irqsave(&opened->mapping_lock);
	if(opened->staging){
		if(unlikely(offset<0||(size_t)offset>opened->map_size||length>opened->map_size-(size_t)offset))r=EINVAL;
		else *address=(uintptr_t)opened->staging+(size_t)offset;
	}else if(opened->orphan){
		/* A mapping made for a window since destroyed still finds its pages. */
		if(unlikely(offset<0||(size_t)offset>opened->orphan_size||length>opened->orphan_size-(size_t)offset))r=EINVAL;
		else *address=(uintptr_t)opened->orphan+(size_t)offset;
	}else r=ENODEV;
	spinlock_unlock_irqrestore(&opened->mapping_lock,flags);
	return r;
}

static int window_device_get_size(file*fo,size_t*size){
	window_file*opened=fo?fo->private:NULL;
	uintn_t flags;
	int r=0;
	if(unlikely(!opened||!size))RET(EBADF);
	flags=spinlock_lock_irqsave(&opened->mapping_lock);
	if(!opened->staging)r=ENODEV;
	else *size=opened->map_size,r=0;
	spinlock_unlock_irqrestore(&opened->mapping_lock,flags);
	return r;
}

const file_operations window_device_fops={
	.open=window_device_open,
	.close=window_device_close,
	.read=window_device_read,
	.read_user=window_device_read_user,
	.ioctl=window_device_ioctl,
	.poll=window_device_poll,
	.map=window_device_map,
	.get_size=window_device_get_size,
};

static int window_device_attach(device*display){
	window_device*windowdev;
	unsigned index=0;
	int r;
	if (unlikely(!display || (display->status != DEVICE_PROBING &&
				 display->status != DEVICE_STARTED)))
		return ENODEV;
	CHKRET(window_device_registry_reserve(&index));
	if(unlikely(!(windowdev=zalloc(sizeof(*windowdev))))){
		r=ENOMEM;
		goto fail_index;
	}
	windowdev->display=display,windowdev->index=index;
	windowdev->manager_generation=1;
	windowdev->accessibility_generation=1;
	mutex_init(&windowdev->lock,"window-device");
	window_device_clipboard_init(windowdev);
	spinlock_init(&windowdev->files_lock);
	if((r=window_compositor_create(display,&windowdev->compositor))!=0)goto fail_device;
	if((r=window_seat_create(
		windowdev->compositor,window_device_seat_event,windowdev,&windowdev->seat
	))!=0)goto fail_compositor;
	snprintf(windowdev->name,sizeof(windowdev->name),"window%u",index);
	if((r=window_device_registry_publish(windowdev))!=0)goto fail_seat;
	if((r=window_input_add_output(windowdev))!=0)goto fail_registered;
	if((r=devfs_register(
		windowdev->name,FILE_CHAR,makedev(WINDOW_DEVICE_MAJOR,index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&window_device_fops,windowdev
	))!=0)goto fail_registered;
	dev_info(display,"registered /dev/%s window compositor",windowdev->name);
	return 0;
	fail_registered:
	window_device_registry_remove(windowdev);
	window_input_remove_output(windowdev);
	while(__atomic_load_n(&windowdev->input_users,__ATOMIC_ACQUIRE)){
		if(sched_is_enabled())task_yield();
		else cpu_relax();
	}
	fail_seat:
	(void)window_seat_destroy(windowdev->seat);
	fail_compositor:
	(void)window_compositor_destroy(windowdev->compositor);
	fail_device:
	free(windowdev);
	fail_index:
	window_device_registry_release(index);
	return r;
}

static int window_device_detach(device*display){
	window_device*windowdev=window_device_find(display);
	window_compositor*compositor;
	window_seat*seat;
	unsigned index;
	char name[24];
	int r;
	if(unlikely(!windowdev))RET(ENODEV);
	window_device_reap_retired(windowdev);
	CHKRET(mutex_lock(&windowdev->lock));
	if(unlikely(windowdev->teardown_complete||(!windowdev->registered&&!windowdev->unregistering))){
		mutex_unlock(&windowdev->lock);
		RET(ENODEV);
	}
	if(unlikely(windowdev->registered&&windowdev->open_count)){
		mutex_unlock(&windowdev->lock);
		RET(EBUSY);
	}
	if(windowdev->registered){
		window_device_registry_disable(windowdev);
		window_input_remove_output(windowdev);
	}
	compositor=windowdev->compositor;
	seat=windowdev->seat;
	index=windowdev->index;
	strlcpy(name,windowdev->name,sizeof(name));
	mutex_unlock(&windowdev->lock);
	r=devfs_unregister(name,FILE_CHAR,makedev(WINDOW_DEVICE_MAJOR,index));
	if(r&&r!=ENODEV)return r;
	while(__atomic_load_n(&windowdev->input_users,__ATOMIC_ACQUIRE)){
		if(sched_is_enabled())task_yield();
		else cpu_relax();
	}
	if(seat){
		r=window_seat_shutdown(seat);
		if(r&&r!=ENODEV&&r!=EOVERFLOW)return r;
		r=window_seat_destroy(seat);
		if(r&&r!=ENODEV)return r;
		(void)mutex_lock_uninterruptible(&windowdev->lock);
		if(windowdev->seat==seat)windowdev->seat=NULL;
		mutex_unlock(&windowdev->lock);
	}
	window_device_clipboard_destroy(windowdev);
	r=window_compositor_destroy(compositor);
	if(r&&r!=ENODEV)return r;
	window_device_registry_remove(windowdev);
	(void)mutex_lock_uninterruptible(&windowdev->lock);
	windowdev->compositor=NULL;
	windowdev->display=NULL;
	windowdev->teardown_complete=true;
	mutex_unlock(&windowdev->lock);
	free(windowdev);
	return 0;
}

static display_client window_client={
	.added=window_device_attach,
	.removed=window_device_detach,
};

static void window_device_init(void){
	int r=display_client_register(&window_client);
	if(r&&r!=EALREADY)log_warn("register display client failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(window_device_init);

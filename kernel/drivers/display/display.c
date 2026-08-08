//
// Created by bigfoot on 2023/11/1.
//

#define TAG "display"
#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<errno.h>
#include<list.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/driver.h>
#include<kernel/driver/serial.h>
#include<kernel/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/driver/display.h>

static display_device*display_from_device(device*dev){
	display_device*display;
	if(unlikely(!dev||!dev->driver||dev->driver->type!=DRIVER_DISPLAY||
	   !(display=dev->data)||!display->registered||display->dev!=dev))return NULL;
	return display;
}

int display_mode_required_size(const display_mode*mode,size_t*required){
	size_t visible;
	if(required)*required=0;
	if(unlikely(!mode))RET(EINVAL);
	CHKRET(screen_required_size(
		mode->width,mode->height,mode->stride,mode->format,&visible
	));
	if(unlikely(mode->buffer_length&&mode->buffer_length<visible))RET(EINVAL);
	if(required)*required=MAX(visible,mode->buffer_length);
	RET(0);
}

static int display_screen_flush(screen*scr,const area*dirty){
	display_device*display;
	const display_driver*driver;
	if(unlikely(!scr||!dirty||!(display=display_from_device(scr->owner))))RET(ENODEV);
	driver=(const display_driver*)display->dev->driver;
	if(!driver->ops||!driver->ops->flush)RET(0);
	return driver->ops->flush(display->dev,dirty);
}

int display_device_init(
	display_device*display,device*dev,
	void*buffer,size_t buffer_length,
	const display_mode*modes,size_t mode_count,size_t current_mode
){
	size_t i,j,required;
	if(unlikely(!display||!dev||!buffer||!buffer_length||!modes||!mode_count||
	   current_mode>=mode_count||!dev->driver||dev->driver->type!=DRIVER_DISPLAY||
	   dev->data!=display))RET(EINVAL);
	for(i=0;i<mode_count;i++){
		CHKRET(display_mode_required_size(&modes[i],&required));
		if(unlikely(required>buffer_length))RET(ENOSPC);
		for(j=0;j<i;j++)if(unlikely(modes[j].id==modes[i].id))RET(EEXIST);
	}
	memzero(display,sizeof(*display));
	CHKRET(screen_init(
		&display->screen,buffer,buffer_length,
		modes[current_mode].width,modes[current_mode].height,
		modes[current_mode].stride,modes[current_mode].format
	));
	display->dev=dev,display->modes=modes,display->mode_count=mode_count;
	display->current_mode=current_mode,display->registered=true;
	display->screen.owner=dev,display->screen.flush=display_screen_flush;
	RET(0);
}

screen*display_get_screen(device*dev){
	display_device*display=display_from_device(dev);
	return display?&display->screen:NULL;
}

size_t display_mode_count(device*dev){
	size_t count=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display))return 0;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(display->registered)count=display->mode_count;
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return count;
}

int display_mode_get(device*dev,size_t index,display_mode*mode){
	int r=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display||!mode))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(index>=display->mode_count))r=ERANGE;
	else *mode=display->modes[index];
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_mode_current(device*dev,size_t*index,display_mode*mode){
	int r=0;
	uintn_t flags;
	display_device*display=display_from_device(dev);
	if(unlikely(!display||(!index&&!mode)))RET(EINVAL);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered||display->current_mode>=display->mode_count))r=ENODEV;
	else{
		if(index)*index=display->current_mode;
		if(mode)*mode=display->modes[display->current_mode];
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_mode_set(device*dev,size_t index){
	int r=0;
	bool switch_mode=false;
	area full;
	size_t required;
	uintn_t flags;
	const display_mode*mode;
	const display_driver*driver;
	display_device*display=display_from_device(dev);
	if(unlikely(!display))RET(EINVAL);
	driver=(const display_driver*)dev->driver;
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(unlikely(!display->registered))r=ENODEV;
	else if(unlikely(index>=display->mode_count))r=ERANGE;
	else if(index==display->current_mode)r=0;
	else if(unlikely(display->screen.changing||display->screen.flushing))r=EBUSY;
	else if(unlikely(!driver->ops||!driver->ops->set_mode))r=ENOTSUP;
	else{
		mode=&display->modes[index];
		r=display_mode_required_size(mode,&required);
		if(!r&&required>display->screen.buffer_size)r=ENOSPC;
		if(!r)display->screen.changing=true,switch_mode=true;
	}
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	if(!switch_mode)return r;
	r=driver->ops->set_mode(dev,mode);
	flags=spinlock_lock_irqsave(&display->screen.lock);
	if(!r){
		display->screen.width=mode->width,display->screen.height=mode->height;
		display->screen.stride=mode->stride,display->screen.format=mode->format;
		display->current_mode=index,display->screen.generation++;
		display->screen.dirty_valid=false;
		full=(area){{0,0},{mode->width,mode->height}};
		r=screen_mark_dirty_locked(&display->screen,&full);
	}
	display->screen.changing=false;
	spinlock_unlock_irqrestore(&display->screen.lock,flags);
	return r;
}

int display_refresh(device*dev){
	screen*scr=display_get_screen(dev);
	if(unlikely(!scr))RET(ENODEV);
	return screen_flush(scr);
}

int display_refresh_area(device*dev,const area*dirty){
	screen*scr=display_get_screen(dev);
	if(unlikely(!scr||!dirty))RET(EINVAL);
	return screen_refresh(scr,dirty);
}

static int console_populate_one(device*pdev){
	int r;
	list_ext*l,*n;
	size_t i=0;
	char buff[128];
	const driver*drv;
	device*ndev;
	if(unlikely(!display_get_screen(pdev)))RET(ENODEV);
	if(likely((l=list_first_ext(pdev->children))))do{
		n=list_next_ext(l);
		LIST_DATA_DECLARE(d,l,device*);
		if(unlikely(!d||!d->driver))continue;
		if(d->driver->type==DRIVER_SERIAL)RET(EALREADY);
	}while((l=n));
	do{
		memzero(buff,sizeof(buff));
		snprintf(buff,sizeof(buff)-1,"console%"FMT_S,i++);
	}while(unlikely(device_find_by_id(buff)));
	if(unlikely(!(drv=driver_find_by_id("screen-vconsole"))))
		e_log_warn(errno?:ENOTSUP,"vconsole driver not found");
	if(unlikely(!(ndev=device_create_by_driver(drv))))
		e_log_warn(errno?:ENOTSUP,"create vconsole failed: %s",strerr);
	strncpy(ndev->id,buff,MIN(sizeof(buff),sizeof(ndev->id))-1);
	if(unlikely((r=device_register(pdev,ndev))!=0))
		e_log_warn(r,"register vconsole failed: %s",strerror(r));
	if(pdev->status==DEVICE_STARTED){
		if(unlikely((r=driver_call_probe(ndev))!=0))
			e_log_warn(r,"probe vconsole failed: %s",strerror(r));
		if(drv->type==DRIVER_SERIAL)serial_logger_register(ndev,LOG_ALL);
	}
	RET(0);
}

int console_populate(void){
	list_ext*l,*n;
	if(likely((l=list_first_ext(drv_devices))))do{
		n=list_next_ext(l);
		LIST_DATA_DECLARE(d,l,device*);
		if(unlikely(!d||!d->driver))continue;
		if(d->driver->type!=DRIVER_DISPLAY)continue;
		if(!d->driver->features.console)continue;
		console_populate_one(d);
	}while((l=n));
	RET(0);
}

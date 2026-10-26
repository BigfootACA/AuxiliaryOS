/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"display-core.h"
#include<kernel/core/initdata.h>
#include<kernel/tty/tty.h>
#include<kernel/tty/tty-stream.h>
#include<kernel/video/bootlogo.h>

static void console_free_child(device*child){
	if(unlikely(!child))return;
	free(child->data);
	free(child);
}

static int console_remove_child(device*child){
	int r;
	if(unlikely(!child))return EINVAL;
	/* Detach first so the output cannot race the display endpoint teardown. */
	if((r=tty_unregister_backend(child))!=0)return r;
	if((r=device_unregister(child))!=0)return r;
	console_free_child(child);
	return 0;
}

int console_populate_one(device*pdev,const driver*drv){
	int r;
	list_ext*l,*n;
	size_t i=0;
	char buff[128];
	device*ndev;
	if(unlikely(!drv))e_log_warn(ENOTSUP,"vconsole driver not found");
	{
		screen*output=display_get_screen(pdev);
		if(!output)RET(ENODEV);
		display_put_screen(output);
	}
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
	if(unlikely(!(ndev=device_create_by_driver(drv)))){
		r=errno?:ENOMEM;
		e_log_warn(r,"create vconsole failed: %s",strerr);
		RET(r);
	}
	strncpy(ndev->id,buff,MIN(sizeof(buff),sizeof(ndev->id))-1);
	if(unlikely((r=device_register(pdev,ndev))!=0)){
		log_warn("register vconsole failed: %s",strerror(r));
		console_free_child(ndev);
		RET(r);
	}
	if(pdev->status==DEVICE_STARTED){
		if(unlikely((r=driver_call_probe(ndev))!=0)){
			int cleanup;
			log_warn("probe vconsole failed: %s",strerror(r));
			if((cleanup=console_remove_child(ndev))!=0)
				log_warn("remove failed vconsole failed: %s",strerror(cleanup));
			RET(r);
		}
		/* Under the boot logo the screen keeps to warnings; every line still reaches the log. */
		if(drv->type==DRIVER_SERIAL)serial_logger_register(ndev,bootlogo_console_level());
	}
	RET(0);
}

int console_populate(void){
	list_ext*l,*n;
	int r,first=0;
	if(likely((l=list_first_ext(drv_devices))))do{
		n=list_next_ext(l);
		LIST_DATA_DECLARE(d,l,device*);
		if(unlikely(!d||!d->driver))continue;
		if(d->driver->type!=DRIVER_DISPLAY)continue;
		if(!d->driver->features.console)continue;
		if((r=console_populate_one(
			d,driver_find_by_id("screen-vconsole")
		))!=0&&!first)first=r;
	}while((l=n));
	RET(first);
}

static int console_display_removed(device*dev);

static int console_display_added(device*dev){
	int r;
	if(dev->status!=DEVICE_STARTED||!dev->driver->features.console)return ENODEV;
	if((r=console_populate_one(dev,driver_find_by_id("screen-vconsole")))!=0)return r;
	if(!tty_is_initialized())return 0;
	if(!(r=tty_populate()))return 0;
	int cleanup=console_display_removed(dev);
	if(cleanup)dev_warn(dev,"remove failed console after tty setup failed: %s",strerror(cleanup));
	return r;
}

static int console_display_removed(device*dev){
	const driver*drv=driver_find_by_id("screen-vconsole");
	int r;
	if(!drv)return 0;
	for(;;){
		device*child=NULL;
		list_ext*l;
		spinlock_lock(&dev->lock);
		if((l=list_first_ext(dev->children)))do{
			LIST_DATA_DECLARE(candidate,l,device*);
			if(candidate&&candidate->driver==drv){child=candidate;break;}
		}while((l=list_next_ext(l)));
		spinlock_unlock(&dev->lock);
		if(!child)return 0;
		if((r=console_remove_child(child))!=0)return r;
	}
}

static display_client console_display_client={
	.added=console_display_added,
	.removed=console_display_removed,
};

static void console_display_init(void){
	int r=display_client_register(&console_display_client);
	if(r&&r!=EALREADY)log_warn("register console display client failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(console_display_init);

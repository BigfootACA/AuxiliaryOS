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
#include<kernel/driver/display.h>

static int console_populate_one(device*pdev){
	int r;
	list_ext*l,*n;
	size_t i=0;
	char buff[128];
	const driver*drv;
	device*ndev;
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

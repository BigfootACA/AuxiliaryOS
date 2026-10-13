#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<limits.h>
#include<list.h>
#include<kernel/core/driver.h>
#include<kernel/tty/serial.h>

weak_func int putchar(char ch){
	list_ext*l;
	int ret=0,r;
	if(likely((l=list_first_ext(drv_devices))))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(unlikely(!dev||!dev->driver))continue;
		if(dev->driver->type!=DRIVER_SERIAL)continue;
		if(dev->status!=DEVICE_STARTED)continue;
		if(!dev->driver->features.console)continue;
		if(!dev->features.console)continue;
		r=serial_call_putc(dev,false,ch);
		ret=MAX(r,ret);
	}while((l=list_next_ext(l)));
	return ret;
}

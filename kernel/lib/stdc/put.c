#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<limits.h>
#include<errno.h>
#include<list.h>
#include<kernel/core/driver.h>
#include<kernel/tty/serial.h>

weak_func int put(const char*str){
	list_ext*l;
	int ret=0,r;
	if(unlikely(!str))ERET(EINVAL);
	if((l=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(!dev||!dev->driver)continue;
		if(dev->driver->type!=DRIVER_SERIAL)continue;
		if(dev->status!=DEVICE_STARTED)continue;
		if(!dev->driver->features.console)continue;
		if(!dev->features.console)continue;
		r=serial_print(dev,str);
		ret=MAX(r,ret);
	}while((l=list_next_ext(l)));
	return ret;
}

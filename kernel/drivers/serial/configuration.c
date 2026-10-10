/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tty/serial.h>
#include<errno.h>

static int configuration_driver(device*dev,const serial_driver**output){
	int r=0;
	if(!dev||!output)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&dev->lock);
	if(!dev->driver)r=EINVAL;
	else if(dev->status!=DEVICE_STARTED)r=ENODEV;
	else if(dev->driver->type!=DRIVER_SERIAL)r=EBADF;
	else *output=(const serial_driver*)dev->driver;
	spinlock_unlock_irqrestore(&dev->lock,flags);
	return r;
}

static int configuration_result(device*dev,int result){
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
	return result;
}

int serial_call_get_configuration(device*dev,serial_configuration*configuration){
	const serial_driver*driver=NULL;
	int r;
	if(!configuration)return EINVAL;
	if((r=configuration_driver(dev,&driver)))return r;
	if(!driver->get_configuration)return ENOTSUP;
	return configuration_result(dev,driver->get_configuration(dev,configuration));
}

int serial_call_set_configuration(device*dev,const serial_configuration*requested,serial_configuration*actual){
	const serial_driver*driver=NULL;
	int r;
	if(!requested||!actual)return EINVAL;
	if((r=configuration_driver(dev,&driver)))return r;
	if(!driver->set_configuration)return ENOTSUP;
	return configuration_result(dev,driver->set_configuration(dev,requested,actual));
}

int serial_call_get_control(device*dev,uint32_t*control){
	const serial_driver*driver=NULL;
	int r;
	if(!control)return EINVAL;
	if((r=configuration_driver(dev,&driver)))return r;
	if(!driver->get_control)return ENOTSUP;
	return configuration_result(dev,driver->get_control(dev,control));
}

int serial_call_set_control(device*dev,uint32_t control){
	const serial_driver*driver=NULL;
	int r;
	if((r=configuration_driver(dev,&driver)))return r;
	if(!driver->set_control)return ENOTSUP;
	return configuration_result(dev,driver->set_control(dev,control));
}

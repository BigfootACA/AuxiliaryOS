/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel serial device class
 *
 */

#include<assert.h>
#include<defines.h>
#include<list.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdarg.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<errno.h>
#include<kernel/fdt.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/driver/serial.h>

static bool serial_log_flush_cb(
	log_level level cdecl_attr_unused,
	const char*buff,
	size_t len,
	void*data
){
	ssize_t ret=-1;
	device*dev=data;
	bool status=false;
	if(unlikely(!buff||!*buff||len<=0))return false;
	if(unlikely(!dev||!dev->driver))return false;
	if(likely(dev->driver->type==DRIVER_SERIAL&&dev->features.logger))
		ret=serial_print_locked(dev,buff);
	if(ret>0)status=len==(size_t)ret;
	return status;
}

int serial_logger_register_locked(device*dev,log_level level){
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))RET(EBADF);
	if(unlikely(!dev->features.logger))RET(ENOTSUP);
	log_backend*e=log_register_flush_cb(dev->id,level,serial_log_flush_cb,(void*)dev);
	if(!e)dev_warn(dev,"register logger failed: %s",strerr);
	RET(e?0:errno);
}
spinlock_lock_func(
	serial_logger_register,int,
	(device*dev,log_level level),(dev,level),
	&dev->lock,dev&&dev->driver,SETERR(EINVAL),
	{if(ret==0)log_flush_all();}
)

int serial_logger_unregister_locked(device*dev){
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))RET(EBADF);
	return log_unregister_flush_cb_by_name(dev->id);
}
spinlock_lock_func(
	serial_logger_unregister,int,
	(device*dev),(dev),
	&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

int serial_call_getc_locked(device*dev,bool nonblock,uint8_t*c){
	if(unlikely(!dev||!dev->driver))ERET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))ERET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))ERET(EBADF);
	serial_driver*drv=(serial_driver*)dev->driver;
	if(likely(drv->getc))return drv->getc(dev,nonblock,c);
	if(likely(drv->read))return serial_call_read_locked(dev,nonblock,c,1);
	ERET(ENOTSUP);
}
spinlock_lock_func(
	serial_call_getc,int,
	(device*dev,bool nonblock,uint8_t*c),
	(dev,nonblock,c),
	&dev->lock,dev&&dev->driver,ENUM(EINVAL)
)

int serial_call_putc_locked(device*dev,bool nonblock,uint8_t c){
	if(unlikely(!dev||!dev->driver))ERET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))ERET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))ERET(EBADF);
	serial_driver*drv=(serial_driver*)dev->driver;
	if(likely(drv->putc))return drv->putc(dev,nonblock,c);
	if(likely(drv->write))return serial_call_write_locked(dev,nonblock,&c,1);
	ERET(ENOTSUP);
}
spinlock_lock_func(
	serial_call_putc,int,
	(device*dev,bool nonblock,uint8_t c),
	(dev,nonblock,c),
	&dev->lock,dev&&dev->driver,ENUM(EINVAL)
)

ssize_t serial_call_read_locked(device*dev,bool nonblock,uint8_t*str,size_t len){
	size_t cnt;
	if(unlikely(!dev||!dev->driver||!str||len<=0))ERET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))ERET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))ERET(EBADF);
	serial_driver*drv=(serial_driver*)dev->driver;
	if(likely(drv->read))return drv->read(dev,nonblock,str,len);
	if(unlikely(!drv->getc))ERET(ENOTSUP);
	for(cnt=0;cnt<len&&serial_call_getc_locked(dev,nonblock,&str[cnt])>0;cnt++);
	if(unlikely(cnt<=0&&errno!=0))return -errno;
	errno=0;
	return cnt;
}
spinlock_lock_func(
	serial_call_read,ssize_t,
	(device*dev,bool nonblock,uint8_t*str,size_t len),
	(dev,nonblock,str,len),
	&dev->lock,dev&&dev->driver,ENUM(EINVAL)
)

ssize_t serial_call_write_locked(device*dev,bool nonblock,uint8_t*str,size_t len){
	size_t cnt;
	if(unlikely(!dev||!dev->driver||!str||len<=0))ERET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))ERET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))ERET(EBADF);
	serial_driver*drv=(serial_driver*)dev->driver;
	if(likely(drv->write))return drv->write(dev,nonblock,str,len);
	if(unlikely(!drv->putc))ERET(ENOTSUP);
	for(cnt=0;cnt<len;cnt++){
		if(cnt>0&&str[cnt]=='\n'&&str[cnt-1]!='\r')
			serial_call_putc_locked(dev,nonblock,'\r');
		if(serial_call_putc_locked(dev,nonblock,str[cnt])<=0)break;
	}
	if(unlikely(cnt<=0&&errno!=0))return -errno;
	errno=0;
	return cnt;
}
spinlock_lock_func(
	serial_call_write,ssize_t,
	(device*dev,bool nonblock,uint8_t*str,size_t len),
	(dev,nonblock,str,len),
	&dev->lock,dev&&dev->driver,ENUM(EINVAL)
)

ssize_t serial_print_locked(device*dev,const char*str){
	if(unlikely(!dev||!dev->driver||!str))ERET(EINVAL);
	return serial_call_write_locked(dev,false,(uint8_t*)str,strlen(str));
}
spinlock_lock_func(
	serial_print,ssize_t,
	(device*dev,const char*str),(dev,str),
	&dev->lock,dev&&dev->driver,ENUM(EINVAL)
)

ssize_t serial_printf(device*dev,const char*fmt,...){
	char*buff;
	va_list va;
	if(unlikely(!dev||!fmt))ERET(EINVAL);
	va_start(va,fmt);
	vasprintf(&buff,fmt,va);
	va_end(va);
	if(!buff)return -1;
	ssize_t r=serial_print(dev,buff);
	free(buff);
	return r;
}

ssize_t serial_print_first(const char*str){
	if(unlikely(!str))ERET(EINVAL);
	device*dev=device_find_by_type(DRIVER_SERIAL);
	if(!dev)XERET(ENODEV);
	return serial_print(dev,str);
}

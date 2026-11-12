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
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/tty/serial.h>

static int serial_call_putc_raw(device*dev,bool nonblock,uint8_t c);
static ssize_t serial_write_raw_driver(
	device*dev,bool nonblock,const uint8_t*str,size_t len,uint32_t flags
);
static ssize_t serial_call_write_raw(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
);

int serial_call_drain_locked(device*dev){
	int ret=0;
	serial_driver*drv;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))RET(EBADF);
	drv=(serial_driver*)dev->driver;
	spinlock_lock(&dev->tx_lock);
	if(drv->tx_drain)ret=drv->tx_drain(dev);
	spinlock_unlock(&dev->tx_lock);
	return ret;
}
spinlock_lock_func(
	serial_call_drain,int,(device*dev),(dev),
	&dev->lock,dev&&dev->driver,ENUM(EINVAL)
)

void serial_drain_all(void){
	list_ext*l;
	if((l=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(!dev||!dev->driver||dev->driver->type!=DRIVER_SERIAL)continue;
		(void)serial_call_drain(dev);
	}while((l=list_next_ext(l)));
}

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
	if(likely(dev->driver->type==DRIVER_SERIAL&&dev->features.logger)){
		serial_driver*drv=(serial_driver*)dev->driver;
		ret=drv->log_write?drv->log_write(dev,buff,len):serial_print_locked(dev,buff);
	}
	if(ret>0)status=len==(size_t)ret;
	return status;
}

int serial_logger_register_locked(device*dev,log_level level){
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))RET(EBADF);
	if(unlikely(!dev->features.logger))RET(ENOTSUP);
	/* A console starts with the next record; the ring keeps the history for
	 * ramoops and dmesg instead of replaying it at line rate here. */
	log_backend*e=log_register_flush_cb_no_replay(dev->id,level,serial_log_flush_cb,(void*)dev);
	int error=e?0:errno;
	if(!e)dev_warn(dev,"register logger failed: %s",strerror(error));
	RET(error);
}
spinlock_lock_func(
	serial_logger_register,int,
	(device*dev,log_level level),(dev,level),
	&dev->lock,dev&&dev->driver,SETERR(EINVAL),
	{
		if(ret==0)log_flush_all();
	}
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

int serial_call_rx_event_wait(device*dev,bool nonblock){
	serial_data_rx_wait wait;
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&dev->lock);
	if(unlikely(!dev->driver)){
		spinlock_unlock(&dev->lock);RET(EINVAL);
	}
	if(unlikely(dev->status!=DEVICE_STARTED)){
		spinlock_unlock(&dev->lock);RET(ENODEV);
	}
	if(unlikely(dev->driver->type!=DRIVER_SERIAL)){
		spinlock_unlock(&dev->lock);RET(EBADF);
	}
	wait=((serial_driver*)dev->driver)->rx_event_wait;
	spinlock_unlock(&dev->lock);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)RET(ENODEV);
	if(unlikely(!wait))RET(ENOTSUP);
	/* The caller pins dev and its backing through the wait and removal drain.
	 * Leave dev->lock before sleeping so cancellation and console TX can proceed. */
	int r=wait(dev,nonblock);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
	return r;
}

int serial_call_rx_cancel(device*dev){
	if(unlikely(!dev))RET(EINVAL);
	/* Removal owns the pinned device/backing; do not acquire a lock it may hold. */
	const driver*base=__atomic_load_n(&dev->driver,__ATOMIC_ACQUIRE);
	if(unlikely(!base))RET(EINVAL);
	if(unlikely(base->type!=DRIVER_SERIAL))RET(EBADF);
	serial_data_rx_cancel cancel=((const serial_driver*)base)->rx_event_cancel;
	if(!cancel)RET(ENOTSUP);
	cancel(dev);
	RET(0);
}

spinlock_lock_func(
	serial_call_getc,int,
	(device*dev,bool nonblock,uint8_t*c),
	(dev,nonblock,c),
	&dev->lock,dev&&dev->driver,ENUM(EINVAL)
)

int serial_call_putc_locked(device*dev,bool nonblock,uint8_t c){
	int ret;
	if(unlikely(!dev))ERET(EINVAL);
	/*
	 * Serial TX interrupts consume the driver's ring without taking this
	 * task-context lock. Keep writers serialized, but leave local interrupts
	 * enabled so a full ring can make progress on the current CPU.
	 */
	spinlock_lock(&dev->tx_lock);
	ret=serial_call_putc_raw(dev,nonblock,c);
	spinlock_unlock(&dev->tx_lock);
	return ret;
}

static int serial_call_putc_raw(device*dev,bool nonblock,uint8_t c){
	if(unlikely(!dev||!dev->driver))ERET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))ERET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))ERET(EBADF);
	serial_driver*drv=(serial_driver*)dev->driver;
	if(likely(drv->putc))return drv->putc(dev,nonblock,c);
	if(likely(drv->write))return serial_call_write_raw(dev,nonblock,&c,1,0);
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
	return serial_call_write_flags_locked(
		dev,nonblock,str,len,SERIAL_WRITE_ONLCR
	);
}

ssize_t serial_call_write_flags_locked(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
){
	ssize_t ret;
	if(unlikely(!dev))ERET(EINVAL);
	spinlock_lock(&dev->tx_lock);
	ret=serial_call_write_raw(dev,nonblock,str,len,flags);
	spinlock_unlock(&dev->tx_lock);
	return ret;
}
spinlock_lock_func(
	serial_call_write_flags,ssize_t,
	(device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags),
	(dev,nonblock,str,len,flags),
	&dev->lock,dev&&dev->driver,ENUM(EINVAL)
)

static ssize_t serial_call_write_raw(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
){
	size_t done=0,end;
	ssize_t ret;
	if(unlikely(!dev||!dev->driver||!str||len<=0))ERET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))ERET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))ERET(EBADF);
	if(!has_bit(flags,SERIAL_WRITE_ONLCR))
		return serial_write_raw_driver(dev,nonblock,str,len,flags);
	flags&=~SERIAL_WRITE_ONLCR;
	while(done<len){
		end=done;
		while(end<len&&!(
			str[end]=='\n'&&(end==0||str[end-1]!='\r')
		))end++;
		if(end>done){
			ret=serial_write_raw_driver(
				dev,nonblock,str+done,end-done,flags
			);
			if(ret<0)return done?(ssize_t)done:ret;
			done+=(size_t)ret;
			if(done<end)return (ssize_t)done;
		}
		if(end==len)break;
		ret=serial_write_raw_driver(
			dev,nonblock,(const uint8_t*)"\r\n",2,flags
		);
		if(ret<0)return done?(ssize_t)done:ret;
		if(ret==0)return (ssize_t)done;
		done++;
		if(ret==1){
			ret=serial_write_raw_driver(
				dev,nonblock,(const uint8_t*)"\n",1,flags
			);
			if(ret!=1)break;
		}
	}
	if(done<len&&errno)return done?(ssize_t)done:-errno;
	errno=0;
	return (ssize_t)done;
}
spinlock_lock_func(
	serial_call_write,ssize_t,
	(device*dev,bool nonblock,uint8_t*str,size_t len),
	(dev,nonblock,str,len),
	&dev->lock,dev&&dev->driver,ENUM(EINVAL)
)

static ssize_t serial_write_raw_driver(
	device*dev,bool nonblock,const uint8_t*str,size_t len,uint32_t flags
){
	size_t cnt;
	serial_driver*drv=(serial_driver*)dev->driver;
	if(likely(drv->write))return drv->write(
		dev,nonblock,(uint8_t*)str,len,flags
	);
	if(unlikely(!drv->putc))ERET(ENOTSUP);
	for(cnt=0;cnt<len;cnt++)
		if(serial_call_putc_raw(dev,nonblock,str[cnt])<=0)break;
	if(unlikely(cnt<=0&&errno!=0))return -errno;
	errno=0;
	return (ssize_t)cnt;
}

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

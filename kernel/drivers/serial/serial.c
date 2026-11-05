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
#include<kernel/task/task.h>
#include<kernel/tty/serial.h>

static int serial_call_putc_raw(device*dev,bool nonblock,uint8_t c);
static ssize_t serial_write_raw_driver(
	device*dev,bool nonblock,const uint8_t*str,size_t len,uint32_t flags
);
static ssize_t serial_call_write_raw(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
);

#ifdef CONFIG_FULL_SELFTEST
static const serial_drain_test_hook*serial_drain_test_registration;
static uint32_t serial_drain_test_active_count;

void serial_drain_test_set_hook(const serial_drain_test_hook*hook){
	__atomic_store_n(&serial_drain_test_registration,hook,__ATOMIC_RELEASE);
}
void serial_drain_test_remove_hook(void){
	__atomic_store_n(&serial_drain_test_registration,NULL,__ATOMIC_RELEASE);
	while(__atomic_load_n(&serial_drain_test_active_count,__ATOMIC_ACQUIRE))task_yield();
}
unsigned serial_drain_test_active(void){
	return __atomic_load_n(&serial_drain_test_active_count,__ATOMIC_ACQUIRE);
}
#endif

int serial_call_drain_locked(device*dev){
	int ret=0;
	serial_driver*drv;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))RET(EBADF);
	/* Device teardown can detach private state before reclaiming the
	 * published serial object.
	 */
	if (unlikely(!dev->data))
		RET(ENODEV);
	drv=(serial_driver*)dev->driver;
	if (drv->tx_drain_ready && !drv->tx_drain_ready(dev))
		RET(ENODEV);
	spinlock_lock(&dev->tx_lock);
	if(drv->tx_drain)ret=drv->tx_drain(dev);
	spinlock_unlock(&dev->tx_lock);
	return ret;
}
int serial_call_drain(device*dev){
	serial_data_tx_drain drain=NULL;
	int r;
	if(unlikely(!dev))RET(EINVAL);
	spinlock_lock(&dev->lock);
	if(!dev->driver)r=EINVAL;
	else if(dev->status!=DEVICE_STARTED)r=ESRCH;
	else if(dev->driver->type!=DRIVER_SERIAL)r=EBADF;
	else if (!dev->data)
		r = ENODEV;
	else{
		serial_driver*drv=(serial_driver*)dev->driver;
		if (drv->tx_drain_ready && !drv->tx_drain_ready(dev)) {
			r = ENODEV;
		} else if (drv->log_replay_slot) {
			drain = drv->tx_drain;
			r = 0;
		} else {
			r = serial_call_drain_locked(dev);
		}
	}
	spinlock_unlock(&dev->lock);
	/* The caller pins backing, as for RX waits and configuration callbacks. */
#ifdef CONFIG_FULL_SELFTEST
	const serial_drain_test_hook*hook;
	while(drain){
		uint32_t active=__atomic_load_n(&serial_drain_test_active_count,__ATOMIC_RELAXED);
		if(!__atomic_compare_exchange_n(&serial_drain_test_active_count,&active,active+1,false,
			__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))continue;
		hook=__atomic_load_n(&serial_drain_test_registration,__ATOMIC_ACQUIRE);
		if(hook&&hook->target==dev&&hook->callback)hook->callback(dev,hook->data);
		__atomic_sub_fetch(&serial_drain_test_active_count,1,__ATOMIC_RELEASE);
		break;
	}
#endif
	if(drain)r=drain(dev);
	return r;
}

void serial_drain_all(void){
	device**devices;
	size_t count;
	if(!(devices=device_bus_snapshot(&count))){
		if(errno)log_warn("serial drain snapshot failed: %s",strerror(errno));
		return;
	}
	for(size_t i=0;i<count;i++){
		device*dev=devices[i];
		if(!dev||!dev->driver||dev->driver->type!=DRIVER_SERIAL)continue;
		(void)serial_call_drain(dev);
	}
	device_bus_snapshot_put(devices,count);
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

static void serial_log_replay_wake(void*data){
	device*dev=data;
	if(!dev||!dev->driver||dev->driver->type!=DRIVER_SERIAL)return;
	serial_driver*drv=(serial_driver*)dev->driver;
	if(drv->log_replay_wake)drv->log_replay_wake(dev);
}

static bool serial_log_async_console(device*dev){
	serial_driver*drv;
	return dev&&dev->driver&&dev->driver->type==DRIVER_SERIAL&&
		dev->parent&&dev->parent->driver&&dev->parent->driver->type==DRIVER_DISPLAY&&
		(drv=(serial_driver*)dev->driver)->log_replay_slot&&drv->log_replay_wake;
}

static int serial_logger_register_mode_locked(device*dev,log_level level,bool replay){
	serial_driver*drv;
	log_backend*e;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))RET(EBADF);
	if(unlikely(!dev->features.logger))RET(ENOTSUP);
	drv=(serial_driver*)dev->driver;
	/* UART output stays synchronous; a display console replays from its worker. */
	bool screen=dev->parent&&dev->parent->driver&&
		dev->parent->driver->type==DRIVER_DISPLAY;
	replay=replay||screen;
	bool async=serial_log_async_console(dev);
	if(async)e=log_register_flush_cb_async(dev->id,level,serial_log_flush_cb,
		serial_log_replay_wake,(void*)dev,drv->log_replay_slot(dev));
	else if(drv->log_write&&drv->log_write_panic_safe)e=replay?
		log_register_flush_cb_panic_safe(dev->id,level,serial_log_flush_cb,(void*)dev):
		log_register_flush_cb_no_replay_panic_safe(dev->id,level,serial_log_flush_cb,(void*)dev);
	else e=replay?log_register_flush_cb(dev->id,level,serial_log_flush_cb,(void*)dev):
		log_register_flush_cb_no_replay(dev->id,level,serial_log_flush_cb,(void*)dev);
	if(e&&async)drv->log_replay_wake(dev);
	int error=e?0:errno;
	if(!e)dev_warn(dev,"register logger failed: %s",strerror(error));
	RET(error);
}

int serial_logger_register_locked(device*dev,log_level level){
	return serial_logger_register_mode_locked(dev,level,false);
}

/* A console that comes up after the boot (no early console) also gets what was logged before it. */
int serial_logger_register_replay_locked(device*dev,log_level level){
	return serial_logger_register_mode_locked(dev,level,true);
}
spinlock_lock_func(
	serial_logger_register,int,
	(device*dev,log_level level),(dev,level),
	&dev->lock,dev&&dev->driver,SETERR(EINVAL),
	{
		if(ret==0&&!serial_log_async_console(dev))log_flush_all();
	}
)

int serial_logger_unregister(device*dev){
	int r;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))RET(EBADF);
	r=log_unregister_flush_cb_by_name(dev->id);
	return r;
}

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
	serial_driver*drv;
	if(unlikely(!dev||!dev->driver))ERET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))ERET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_SERIAL))ERET(EBADF);
	drv=(serial_driver*)dev->driver;
	if(likely(drv->putc))return drv->putc(dev,nonblock,c);
	if(likely(drv->write))return (int)serial_call_write_raw(dev,nonblock,&c,1,0);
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

ssize_t serial_call_write_flags(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
){
	serial_write task_write=NULL;
	ssize_t ret;
	if(unlikely(!dev))ERET(EINVAL);
	spinlock_lock(&dev->lock);
	if(!dev->driver){
		spinlock_unlock(&dev->lock);
		ERET(EINVAL);
	}
	if(dev->status!=DEVICE_STARTED){
		spinlock_unlock(&dev->lock);
		ERET(ESRCH);
	}
	if(dev->driver->type!=DRIVER_SERIAL){
		spinlock_unlock(&dev->lock);
		ERET(EBADF);
	}
	task_write=((serial_driver*)dev->driver)->task_write;
	if(!task_write){
		ret=serial_call_write_flags_locked(dev,nonblock,str,len,flags);
		spinlock_unlock(&dev->lock);
		return ret;
	}
	spinlock_unlock(&dev->lock);
	return task_write(dev,nonblock,str,len,flags);
}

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

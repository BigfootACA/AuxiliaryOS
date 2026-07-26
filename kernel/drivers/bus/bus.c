/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel bus device class
 *
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<libfdt.h>
#include<kernel/kernel.h>
#include<kernel/log.h>
#include<kernel/memory.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/driver/bus.h>

int bus_call_translate_locked(device*dev,uint64_t input,uint64_t*output){
	int r;
	device*bus;
	if(unlikely(!dev||!dev->driver||!output))RET(EINVAL);
	*output=input;
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_BUS))RET(EBADF);
	bus_driver*drv=(bus_driver*)dev->driver;
	bus=device_find_bus_locked(dev);
	if(likely(drv->translate)){
		spinlock_with(&dev->lock,r=drv->translate(dev,input,output));
		if(unlikely(r!=0))return r;
		if(bus)r=bus_call_translate_locked(bus,*output,output);
		return r;
	}
	RET(ENOTSUP);
}
spinlock_lock_func(
	bus_call_translate,int,(device*dev,uint64_t input,uint64_t*output),
	(dev,input,output),&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

device*device_find_bus_locked(device*dev){
	if(unlikely(!dev||!dev->driver))EPRET(EINVAL);
	while((dev=dev->parent)){
		if(unlikely(!dev->driver))continue;
		if(dev->driver->type!=DRIVER_BUS)continue;
		errno=0;
		return dev;
	}
	EPRET(ENOENT);
}
spinlock_lock_func(
	device_find_bus,device*,(device*dev),
	(dev),&dev->lock,dev&&dev->driver,PSETERR(EINVAL)
)

void device_retranslate_locked(device*dev){
	device_mem*mem;
	device*bus=NULL;
	memory_map_flags flags={.num=MEM_FLAG_RW};
	if(unlikely(!dev||!dev->driver))return;
	if(!dev->driver->features.translatable)return;
	if(unlikely(!(bus=device_find_bus_locked(dev))))return;
	if(likely((mem=dev->res)))do{
		uint64_t phys=0,virt;
		int r=bus_call_translate_locked(bus,mem->real,&phys);
		if(unlikely(r!=0))continue;
		virt=mm_map_kernel_phy_mem(phys,mem->length,MEM_MMIO,flags);
		if(unlikely(virt==UINTN_MAX)){
			dev_err(dev,"remap device memory 0x%"FMT_HN" failed: %s",mem->real,strerr);
			continue;
		}
		mem->base=virt;
	}while((mem=mem->next));
}
spinlock_lock_func_void(
	device_retranslate,(device*dev),
	(dev),&dev->lock,dev&&dev->driver
)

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
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/bus/bus.h>

int bus_call_translate_locked(device*dev,uint64_t input,uint64_t*output){
	int r;
	device*bus;
	if(unlikely(!dev||!dev->driver||!output))RET(EINVAL);
	*output=input;
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_BUS))RET(EBADF);
	bus=device_find_bus_locked(dev);
	if(dev->driver->features.bus_translate){
		bus_driver*drv=(bus_driver*)dev->driver;
		if(unlikely(!drv->translate))RET(EINVAL);
		spinlock_with(&dev->lock,r=drv->translate(dev,input,output));
		if(unlikely(r!=0))return r;
		if(bus)r=bus_call_translate_locked(bus,*output,output);
		return r;
	}
	if(bus)return bus_call_translate_locked(bus,input,output);
	return 0;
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
	if (dev->features.physical_resources)
		return;
	if(unlikely(!(bus=device_find_bus_locked(dev))))return;
	if(likely((mem=dev->res)))do{
		uint64_t phys=0,virt;
		bool identity;
		mem_type type=MEM_MMIO;
		flags.num=MEM_FLAG_RW;
		if(dev->driver->features.write_combine){
			type=MEM_RESERVED;
			flags.num|=MEM_FLAG_UNCACHED;
		}
		int r=bus_call_translate_locked(bus,mem->real,&phys);
		if(unlikely(r!=0))continue;
		if(mem->mapping&&mm_virt_to_phys((uintn_t)mem->base)==phys)continue;
		identity=phys==mem->real&&mem->real<=UINTN_MAX-VIRT_MEMORY_START&&
			mem->base==VIRT_MEMORY_START+(uintn_t)mem->real;
		if(identity)continue;
		virt=mm_map_kernel_phy_mem(phys,mem->length,type,flags);
		if(unlikely(virt==0)){
			dev_err(dev,"remap device memory 0x%"FMT_H64" failed: %s",mem->real,strerr);
			continue;
		}
		void*old_mapping=mem->mapping;
		mem->base=virt;
		mem->mapping=virt>=VIRT_VMALLOC_START&&virt<VIRT_VMALLOC_END?
			(void*)(uintptr_t)round_down(virt,PAGE_SIZE):NULL;
		if(old_mapping)vfree(old_mapping);
	}while((mem=mem->next));
}
spinlock_lock_func_void(
	device_retranslate,(device*dev),
	(dev),&dev->lock,dev&&dev->driver
)

/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel driver base functions
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<limits.h>
#include<string.h>
#include<stddef.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/bus/bus.h>

static void device_mem_free_rec(device_mem*f){
	if(unlikely(!f))return;
	device_mem_free_rec(f->next);
	if(f->mapping)vfree(f->mapping);
	free(f);
}

void device_mem_free_all(device*dev){
	errno=0;
	if(unlikely(!dev))return;
	device_mem_free_rec(dev->res);
	dev->res=NULL;
}

static device_mem*device_mem_get_int(
	device*dev,
	device_mem**prev,
	uintptr_t base
){
	errno=0;
	device_mem**start;
	if(unlikely(!dev||!dev->driver))EPRET(EINVAL);
	for(start=&dev->res;*start;start=&(*start)->next){
		if((*start)->base==base)return *start;
		if(prev)*prev=*start;
	}
	EPRET(ENOENT);
}

device_mem*device_mem_get_locked(device*dev,uintptr_t base){
	return device_mem_get_int(dev,NULL,base);
}
spinlock_lock_func(
	device_mem_get,device_mem*,(device*dev,uintptr_t base),
	(dev,base),&dev->lock,dev&&dev->driver,PSETERR(EINVAL)
)

device_mem*device_mem_add_locked(device*dev,uintptr_t base,uintn_t length){
	device*bus;
	device_mem*mem=NULL,*existing,**start;
	if(unlikely(!dev||!dev->driver||length<=0))EPRET(EINVAL);
	if(unlikely(base>=PHY_ADDR_MAX||base+length>PHY_ADDR_MAX))EPRET(EINVAL);
	for(existing=dev->res;existing;existing=existing->next)
		if(existing->real==base)EPRET(EEXIST);
	for(start=&dev->res;*start;start=&(*start)->next);
	if(unlikely(!(mem=zalloc(sizeof(device_mem)))))EPRET(ENOMEM);
	mem->next=NULL,mem->base=base,mem->real=base,mem->length=length;
	mem->flags=MEM_FLAG_RW;
	if (!dev->features.physical_resources && dev->driver->features.translatable) {
		bus = device_find_bus_locked(dev);
		if (bus)
			bus_call_translate_locked(bus, mem->real, &mem->base);
	}
	if(mm_phy_is_initialized()){
		int r=mm_add_device_mem_locked(dev,mem);
		if(r!=0&&r!=EEXIST){
			dev_warn(dev,"add device memory failed: %s",strerror(r));
			free(mem);
			EPRET(r);
		}
		if(r==EEXIST){
			for(existing=dev->res;existing;existing=existing->next){
				if(existing->real!=base)continue;
				if(existing->length<length){
					errno=ERANGE;
					free(mem);
					return NULL;
				}
				free(mem);
				errno=0;
				return existing;
			}
		}
	}
	if(mem->real==mem->base||mem->base<VIRT_MEMORY_START){
		memory_map_flags flags={.num=mem->flags};
		mem_type type=MEM_MMIO;
		if(dev->driver->features.write_combine){
			/* A framebuffer is reserved Normal-NC memory, not a
			 * device window. */
			type=MEM_RESERVED;
			flags.num|=MEM_FLAG_UNCACHED;
			mem->flags=flags.num;
		}
		if(mm_phy_range_nomap(mem->base,mem->length))
			mem->flags|=MEM_FLAG_NOMAP;
		uintn_t virt=mm_map_kernel_phy_mem(mem->base,mem->length,type,flags);
		/* The first linear page is the kernel's null-address guard. */
		if(unlikely(
			virt==0||
			(virt>=VIRT_MEMORY_START&&virt<VIRT_MEMORY_START+PAGE_SIZE)
		)){
			if(virt!=0)errno=EFAULT;
			dev_err(dev,"remap device memory 0x%"FMT_H64" failed: %s",mem->real,strerr);
			free(mem);
			return NULL;
		}
		mem->base=virt;
		if(virt>=VIRT_VMALLOC_START&&virt<VIRT_VMALLOC_END)
			mem->mapping=(void*)(uintptr_t)round_down(virt,PAGE_SIZE);
	}
	*start=mem,errno=0;
	return mem;
}
spinlock_lock_func(
	device_mem_add,device_mem*,
	(device*dev,uintptr_t base,uintn_t length),
	(dev,base,length),
	&dev->lock,dev&&dev->driver,PSETERR(EINVAL)
)

int device_mem_remove_locked(device*dev,uintptr_t base){
	device_mem*prev=NULL,*target=NULL;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(!(target=device_mem_get_int(
		dev,&prev,base
	))))EXRET(ENOENT);
	if(target==dev->res)dev->res=target->next;
	else if(prev)prev->next=target->next;
	if(target->mapping)vfree(target->mapping);
	free(target);
	RET(0);
}
spinlock_lock_func(
	device_mem_remove,int,
	(device*dev,uintptr_t base),(dev,base),
	&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel clock device class
 *
 */

#include<defines.h>
#include<assert.h>
#include<list.h>
#include<stdbool.h>
#include<stdint.h>
#include<libfdt.h>
#include<errno.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/driver/clock.h>

int clock_call_enable_locked(device*dev,uint64_t id){
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_CLOCK))RET(EBADF);
	clock_driver*drv=(clock_driver*)dev->driver;
	if(likely(drv->enable))return drv->enable(dev,id);
	RET(ENOTSUP);
}
spinlock_lock_func(
	clock_call_enable,int,(device*dev,uint64_t id),
	(dev,id),&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

int clock_call_disable_locked(device*dev,uint64_t id){
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_CLOCK))RET(EBADF);
	clock_driver*drv=(clock_driver*)dev->driver;
	if(likely(drv->disable))return drv->disable(dev,id);
	RET(ENOTSUP);
}
spinlock_lock_func(
	clock_call_disable,int,(device*dev,uint64_t id),
	(dev,id),&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

int clock_call_get_rate_locked(device*dev,uint64_t id,uint64_t*out){
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(likely(out))*out=0;
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_CLOCK))RET(EBADF);
	clock_driver*drv=(clock_driver*)dev->driver;
	if(likely(drv->get_rate))return drv->get_rate(dev,id,out);
	RET(ENOTSUP);
}
spinlock_lock_func(
	clock_call_get_rate,int,(device*dev,uint64_t id,uint64_t*out),
	(dev,id,out),&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

int clock_call_set_rate_locked(device*dev,uint64_t id,uint64_t in){
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	if(unlikely(dev->status!=DEVICE_STARTED))RET(ESRCH);
	if(unlikely(dev->driver->type!=DRIVER_CLOCK))RET(EBADF);
	clock_driver*drv=(clock_driver*)dev->driver;
	if(likely(drv->set_rate))return drv->set_rate(dev,id,in);
	RET(ENOTSUP);
}
spinlock_lock_func(
	clock_call_set_rate,int,(device*dev,uint64_t id,uint64_t in),
	(dev,id,in),&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

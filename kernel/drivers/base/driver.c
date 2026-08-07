/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel driver base functions
 *
 */

#define TAG "driver"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<libfdt.h>
#include<stddef.h>
#include<string.h>
#include<list.h>
#include<kernel/log.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/irq.h>
#include<kernel/spinlock.h>
#include<kernel/driver.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<platform.h>

static void scan_driver(device*parent,fdt*fdt,int off){
	int r;
	of_node node;
	device*dev=NULL;
	of_match*match=NULL;
	const driver*drv=NULL;
	if(!parent)parent=drv_system;
	if(!fdt_is_enabled(*fdt,off))return;
	if((dev=device_find_by_node(*fdt,off)))parent=dev;
	else if((drv=driver_find_by_node(*fdt,off,&match))){
		if(unlikely(!(dev=device_create_by_driver(drv))))
			EDONE(log_warn("create device failed: %s",strerr));
		node.fdt=fdt,node.node=off,node.match=match;
		if(unlikely(device_fill_of_node(dev,&node)!=0))
			EDONE(log_warn("fill of node failed: %s",strerr));
		if(unlikely(device_register(parent,dev)!=0))
			EDONE(log_warn("register device %s failed: %s",dev->id,strerr));
		parent=dev;
	}
	if((r=fdt_first_subnode(*fdt,off))>=0)do{
		scan_driver(parent,fdt,r);
	}while((r=fdt_next_subnode(*fdt,r))>=0);
	done:;
}

void driver_scan_all(void){
	int root=fdt_path_offset(fdt_address,"/");
	scan_driver(drv_system,&fdt_address,root);
}

const driver*driver_find_by_id(const char*id){
	driver*driver;
	if(unlikely(!id||!*id))return NULL;
	FOREACH_INITDATA(INITDATA_DRIVER,l){
		if(unlikely(!(driver=l.data->value)))continue;
		if(strcmp(driver->id,id)!=0)continue;
		return driver;
	}
	return NULL;
}

const driver*driver_find_by_compatible(const char*comp,int len,of_match**match){
	size_t i;
	of_match*m;
	driver*driver;
	if(unlikely(!comp||len<=0))return NULL;
	FOREACH_INITDATA(INITDATA_DRIVER,l){
		if(unlikely(!(driver=l.data->value)||!driver->of))continue;
		for(i=0;(m=&driver->of[i])->compatible;i++){
			if(strlen(m->compatible)!=(size_t)len)continue;
			if(strncmp(m->compatible,comp,len)!=0)continue;
			if(match)*match=m;
			return driver;
		}
	}
	return NULL;
}

const driver*driver_find_by_node(fdt fdt,int off,of_match**match){
	int i,r,cnt;
	const char*comp;
	const driver*driver;
	if(!fdt_is_enabled(fdt,off))return NULL;
	r=fdt_stringlist_count(fdt,off,"compatible");
	if(unlikely(r<=0))return NULL;
	for(i=0,cnt=r;i<cnt;i++){
		if(!(comp=fdt_stringlist_get(
			fdt,off,"compatible",i,&r
		))||r<=0)continue;
		driver=driver_find_by_compatible(comp,r,match);
		if(driver)return driver;
	}
	return NULL;
}

int driver_call_probe_locked(device*dev){
	int r=0;
	of_node parent;
	device*provider;
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	switch(dev->status){
		case DEVICE_PROBING:
		case DEVICE_REMOVING:
			RET(EBUSY);
		case DEVICE_STARTED:
			RET(EALREADY);
		case DEVICE_DEFERRED:
			dev_notice(dev,"try re-probe failed device");
		default:;
	}
	if(dev->parent&&dev->parent->status!=DEVICE_STARTED)
		RET(EPROBE_DEFER);
	if(dev->driver->features.irq){
		/* IRQ consumers must not register against an uninitialised domain.
		 * Resolve the DT parent to a device so probe order follows the actual
		 * hardware topology rather than the FDT traversal order. */
		r=of_irq_get_parent(&dev->of,&parent);
		if(unlikely(r!=0))RET(r==ENOENT?ENODEV:r);
		provider=device_find_by_node(
			of_node_get_fdt(&parent),parent.node
		);
		if(unlikely(!provider||!provider->driver||
			provider->driver->type!=DRIVER_INTC))
			RET(EPROBE_DEFER);
		if(unlikely(provider->status!=DEVICE_STARTED||!irq_is_ready()))
			RET(EPROBE_DEFER);
	}
	device_retranslate_locked(dev);
	dev->status=DEVICE_PROBING;
	if(likely(dev->driver->probe))
		r=dev->driver->probe(dev);
	if(likely(r==0))dev->status=DEVICE_STARTED;
	else if(r==EPROBE_DEFER)dev->status=DEVICE_DEFERRED;
	else{
		dev->status=DEVICE_FAILED;
		dev_warn(
			dev,"probe of %s (%s) failed: %s",
			dev->id,dev->driver->id,strerror(r)
		);
	}
	mem_barrier();
	return r;
}

spinlock_lock_func(
	driver_call_probe,int,(device*dev),
	(dev),&dev->lock,dev&&dev->driver,SETERR(EINVAL)
)

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "amba"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/bus/amba.h>

#define AMBA_PIDR0 0xfe0U
#define AMBA_CIDR0 0xff0U
#define AMBA_DEVARCH 0xfbcU
#define AMBA_DEVTYPE 0xfccU
#define AMBA_COMPONENT_SIZE 0x1000U

static uint32_t amba_read_id(uint8_t*base,unsigned offset){
	uint32_t id=0;
	for(unsigned index=0;index<4;index++)
		id|=(mmio_read32(base+offset+index*4U)&0xffU)<<(index*8U);
	return id;
}

static const amba_id*amba_match_id(
	const amba_device*adev,const amba_id*ids,size_t count
){
	for(size_t index=0;index<count;index++){
		const amba_id*id=&ids[index];
		if(!id->mask||(adev->periphid&id->mask)!=id->id)continue;
		if(id->devarch_mask&&(
			adev->cid!=CORESIGHT_CID||
			(adev->devarch&id->devarch_mask)!=id->devarch||
			adev->devtype!=id->devtype))continue;
		return id;
	}
	return NULL;
}

int amba_device_power_get(amba_device*adev){
	int r=0;
	if(unlikely(!adev||!adev->initialized))return EINVAL;
	spinlock_lock(&adev->lock);
	if(adev->power_count==UINT_MAX)r=EOVERFLOW;
	else if(adev->power_count==0&&adev->pclk)
		r=clk_prepare_enable(adev->pclk);
	if(!r)adev->power_count++;
	spinlock_unlock(&adev->lock);
	return r;
}

int amba_device_power_put(amba_device*adev){
	if(unlikely(!adev||!adev->initialized))return EINVAL;
	spinlock_lock(&adev->lock);
	if(unlikely(!adev->power_count)){
		spinlock_unlock(&adev->lock);
		return EINVAL;
	}
	if(--adev->power_count==0&&adev->pclk)
		clk_disable_unprepare(adev->pclk);
	spinlock_unlock(&adev->lock);
	return 0;
}

int amba_device_cleanup(amba_device*adev){
	int r;
	if(unlikely(!adev||!adev->initialized))return EINVAL;
	spinlock_lock(&adev->lock);
	if(adev->power_count>1U){
		spinlock_unlock(&adev->lock);
		return EBUSY;
	}
	spinlock_unlock(&adev->lock);
	if(adev->power_count)amba_device_power_put(adev);
	if(adev->reset&&adev->reset_deasserted){
		if((r=reset_control_assert(adev->reset))!=0)return r;
		adev->reset_deasserted=false;
	}
	reset_control_put(adev->reset);
	clk_put(adev->pclk);
	adev->reset=NULL,adev->pclk=NULL,adev->initialized=false;
	return 0;
}

int amba_device_init(
	amba_device*adev,device*dev,const amba_id*ids,size_t id_count
){
	uint8_t*component;
	bool invalid;
	int r;
	invalid=!adev||!dev||!ids||!id_count||!dev->res;
	if(!invalid)invalid=!dev->res->base||dev->res->base>(uint64_t)(uintptr_t)-1;
	if(!invalid)invalid=dev->res->length<AMBA_COMPONENT_SIZE||dev->res->length>SIZE_MAX;
	if(unlikely(invalid))return EINVAL;
	memzero(adev,sizeof(*adev));
	adev->dev=dev,adev->base=(uint8_t*)(uintptr_t)dev->res->base;
	adev->size=(size_t)dev->res->length;
	spinlock_init(&adev->lock);
	errno=0;
	adev->pclk=clk_get_optional(dev,"apb_pclk");
	if(!adev->pclk&&errno)return errno;
	if(adev->pclk&&(r=clk_prepare_enable(adev->pclk))!=0)goto fail;
	adev->power_count=1;
	errno=0;
	adev->reset=reset_control_get_optional(dev,NULL);
	if(!adev->reset&&errno){
		r=errno;
		goto fail;
	}
	if(adev->reset){
		if((r=reset_control_deassert(adev->reset))!=0)goto fail;
		adev->reset_deasserted=true;
	}
	component=adev->base+adev->size-AMBA_COMPONENT_SIZE;
	adev->periphid=amba_read_id(component,AMBA_PIDR0);
	adev->cid=amba_read_id(component,AMBA_CIDR0);
	if(adev->cid!=AMBA_CID&&adev->cid!=CORESIGHT_CID){
		r=ENODEV;
		goto fail;
	}
	if(adev->cid==CORESIGHT_CID){
		adev->devarch=mmio_read32(component+AMBA_DEVARCH);
		adev->devtype=mmio_read32(component+AMBA_DEVTYPE)&0xffU;
	}
	if(!(adev->id=amba_match_id(adev,ids,id_count))){
		r=ENODEV;
		goto fail;
	}
	for(unsigned index=0;index<AMBA_NR_IRQS;index++){
		unsigned irq;
		irq_type type;
		r=of_irq_get(&dev->of,(int)index,&irq,&type);
		if(r==ENOENT||r==ENODEV){
			r=0;
			break;
		}
		if(r)goto fail;
		adev->irqs[index]=irq,adev->irq_types[index]=type;
		adev->num_irqs=index+1U;
	}
	adev->initialized=true;
	dev_dbg(dev,"AMBA component pid=%#x cid=%#x devarch=%#x devtype=%#x",adev->periphid,adev->cid,adev->devarch,adev->devtype);
	return 0;

	fail:
	if(adev->reset&&adev->reset_deasserted)
		reset_control_assert(adev->reset);
	reset_control_put(adev->reset);
	if(adev->power_count&&adev->pclk)clk_disable_unprepare(adev->pclk);
	clk_put(adev->pclk);
	memzero(adev,sizeof(*adev));
	return r;
}

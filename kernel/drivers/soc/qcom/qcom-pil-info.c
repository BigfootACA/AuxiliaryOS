/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PIL relocation information, adapted from Linux mainline. */

#define TAG "qcom-pil-info"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/pil-info.h>
#include<platform.h>

#define PIL_RELOC_NAME_LEN  8U
#define PIL_RELOC_ENTRY_LEN 20U

typedef struct qcom_pil_info{
	device*dev;
	void*mapping;
	uint8_t*base;
	size_t size;
	size_t entries;
}qcom_pil_info;

static mutex pil_info_lock=mutex_initiator("qcom-pil-info");
static qcom_pil_info*pil_info_active;

static uint32_t pil_read_le32(const uint8_t*address){
	return (uint32_t)mmio_read8((void*)address)|
		((uint32_t)mmio_read8((void*)(address+1))<<8)|
		((uint32_t)mmio_read8((void*)(address+2))<<16)|
		((uint32_t)mmio_read8((void*)(address+3))<<24);
}

static void pil_write_le32(uint8_t*address,uint32_t value){
	for(unsigned i=0;i<sizeof(value);i++)mmio_write8(address+i,(uint8_t)(value>>(i*8U)));
}

static void pil_clear(uint8_t*base,size_t size){
	for(size_t i=0;i<size;i++)mmio_write8(base+i,0);
	mem_barrier();
}

int qcom_pil_info_store(const char*image,uint64_t base,size_t size){
	char requested[PIL_RELOC_NAME_LEN]={0};
	qcom_pil_info*info;
	uint8_t*entry=NULL;
	size_t name_length;
	int r;
	if(unlikely(!image||!image[0]))return EINVAL;
	if(unlikely(size>UINT32_MAX))return EOVERFLOW;
	name_length=strnlen(image,PIL_RELOC_NAME_LEN);
	memcpy(requested,image,name_length);
	if((r=mutex_lock(&pil_info_lock))!=0)return r;
	info=pil_info_active;
	if(unlikely(!info)){
		r=ENODEV;
		goto out;
	}
	for(size_t i=0;i<info->entries;i++){
		uint8_t*candidate=info->base+i*PIL_RELOC_ENTRY_LEN;
		char current[PIL_RELOC_NAME_LEN];
		for(unsigned j=0;j<PIL_RELOC_NAME_LEN;j++)current[j]=(char)mmio_read8(candidate+j);
		if(!current[0]){
			entry=candidate;
			break;
		}
		if(memcmp(current,requested,sizeof(current))==0){
			entry=candidate;
			break;
		}
	}
	if(unlikely(!entry)){
		r=ENOSPC;
		goto out;
	}
	for(unsigned i=0;i<PIL_RELOC_NAME_LEN;i++)mmio_write8(entry+i,(uint8_t)requested[i]);
	pil_write_le32(entry+PIL_RELOC_NAME_LEN,(uint32_t)base);
	pil_write_le32(entry+PIL_RELOC_NAME_LEN+4U,(uint32_t)(base>>32));
	pil_write_le32(entry+PIL_RELOC_NAME_LEN+8U,(uint32_t)size);
	/* Flush posted writes before firmware or crash-dump code observes them. */
	(void)pil_read_le32(entry+PIL_RELOC_NAME_LEN+8U);
	mem_barrier();
	r=0;
out:
	mutex_unlock(&pil_info_lock);
	return r;
}

static int qcom_pil_info_probe(device*dev){
	qcom_pil_info*info;
	uint64_t physical,length;
	size_t offset,span;
	memory_map_flags flags={.num=MEM_FLAG_RW};
	int r;
	if(unlikely(!dev))return EINVAL;
	info=dev->data;
	if(unlikely(!info||of_get_reg(&dev->of,1,NULL,NULL)))return EINVAL;
	if((r=of_address_to_resource(&dev->of,0,&physical,&length)))return r;
	if(length<PIL_RELOC_ENTRY_LEN||length>SIZE_MAX||physical>UINTN_MAX||
	   length-1U>UINTN_MAX-physical)return ERANGE;
	offset=(size_t)(physical&(PAGE_SIZE-1U));
	if(length>SIZE_MAX-offset||length+offset>SIZE_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	span=round_up((size_t)length+offset,PAGE_SIZE);
	memzero(info,sizeof(*info));
	info->dev=dev;
	info->mapping=vmap_phys((uintn_t)(physical-offset),span,MEM_MMIO,flags);
	if(!info->mapping)return errno?:ENOMEM;
	info->base=(uint8_t*)info->mapping+offset;
	info->size=(size_t)length;
	info->entries=info->size/PIL_RELOC_ENTRY_LEN;
	if((r=mutex_lock(&pil_info_lock))!=0)goto fail;
	if(pil_info_active)r=EBUSY;
	else{
		pil_clear(info->base,info->size);
		pil_info_active=info;
		r=0;
	}
	mutex_unlock(&pil_info_lock);
	if(r)goto fail;
	dev_debug(dev,"PIL relocation table at %#"FMT_H64" has %zu entries",physical,info->entries);
	return 0;
fail:
	vfree(info->mapping);
	memzero(info,sizeof(*info));
	return r;
}

static int qcom_pil_info_remove(device*dev){
	qcom_pil_info*info;
	int r;
	if(unlikely(!dev||!dev->data))return EINVAL;
	info=dev->data;
	if((r=mutex_lock(&pil_info_lock))!=0)return r;
	if(pil_info_active==info)pil_info_active=NULL;
	else r=ENODEV;
	mutex_unlock(&pil_info_lock);
	if(!r){vfree(info->mapping);memzero(info,sizeof(*info));}
	return r;
}

static const of_match qcom_pil_info_matches[]={
	{"qcom,pil-reloc-info",NULL},
	{NULL,NULL},
};

static driver qcom_pil_info_driver={
	.id="qcom-pil-info",
	.name="Qualcomm PIL relocation information",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_pil_info),
	.probe=qcom_pil_info_probe,
	.remove=qcom_pil_info_remove,
	.of=(of_match*)qcom_pil_info_matches,
};
REGISTER_DRIVER(qcom_pil_info_driver);

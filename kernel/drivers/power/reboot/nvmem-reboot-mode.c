/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic NVMEM reboot-mode support, based on Linux nvmem-reboot-mode.c
 * and reboot-mode.c.
 */

#define TAG "nvmem-reboot-mode"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/storage/eeprom.h>
#include<kernel/core/reboot.h>

#define NVMEM_REBOOT_MODE_PREFIX "mode-"
#define NVMEM_REBOOT_MODE_PREFIX_LEN (sizeof(NVMEM_REBOOT_MODE_PREFIX)-1U)
#define NVMEM_REBOOT_COMMAND_MAX 109U

typedef struct nvmem_reboot_mode_entry{
	const char*name;
	uint32_t magic;
}nvmem_reboot_mode_entry;

/* Bindings whose modes are fixed by the driver instead of mode-* properties. */
typedef struct nvmem_reboot_binding{
	const char*cell;
	const nvmem_reboot_mode_entry*modes;
	unsigned count;
}nvmem_reboot_binding;

/* Restart reasons of downstream Linux qcom-reboot-reason.c. */
static const nvmem_reboot_mode_entry qcom_reboot_reason_modes[]={
	{"recovery",0x01},
	{"bootloader",0x02},
	{"rtc",0x03},
	{"dm-verity device corrupted",0x04},
	{"dm-verity enforcing",0x05},
	{"keys clear",0x06},
	{"panic",0x21},
	{"normal",0x20},
};

static const nvmem_reboot_binding qcom_reboot_reason_binding={
	.cell="restart_reason",
	.modes=qcom_reboot_reason_modes,
	.count=ARRAY_SIZE(qcom_reboot_reason_modes),
};

typedef struct nvmem_reboot_mode{
	device*dev;
	nvmem_cell*cell;
	nvmem_reboot_mode_entry*modes;
	unsigned mode_count;
	size_t cell_size;
	bool notifier_registered;
}nvmem_reboot_mode;

static int nvmem_reboot_parse_property(fdt tree,const struct fdt_property*property,const char**name,uint32_t*magic){
	const char*property_name;
	unsigned length;
	if(unlikely(!tree||!property))return EINVAL;
	property_name=fdt_string(tree,(int)fdt32_to_cpu(property->nameoff));
	if(!property_name)return EINVAL;
	if(strncmp(property_name,NVMEM_REBOOT_MODE_PREFIX,NVMEM_REBOOT_MODE_PREFIX_LEN)!=0)return ENOENT;
	if(name)*name=property_name+NVMEM_REBOOT_MODE_PREFIX_LEN;
	if(!property_name[NVMEM_REBOOT_MODE_PREFIX_LEN])return EINVAL;
	length=fdt32_to_cpu(property->len);
	if(length!=sizeof(fdt32_t))return ENODATA;
	if(magic)*magic=fdt32_to_cpu(*(const fdt32_t*)property->data);
	return 0;
}

static int nvmem_reboot_load_modes(nvmem_reboot_mode*reboot){
	const struct fdt_property*property;
	fdt tree=of_node_get_fdt(&reboot->dev->of);
	unsigned count=0,index=0;
	const char*name;
	int offset,length,r;
	if(unlikely(!tree))return ENODEV;
	fdt_for_each_property_offset(offset,tree,reboot->dev->of.node){
		property=fdt_get_property_by_offset(tree,offset,&length);
		if(!property)continue;
		name=NULL;
		r=nvmem_reboot_parse_property(tree,property,&name,NULL);
		if(!r)count++;
		else if(r==ENOENT)continue;
		else if(r==ENODATA){
			dev_err(reboot->dev,"reboot mode %s has no magic number",name);
			continue;
		}else{
			dev_err(reboot->dev,"invalid reboot-mode property");
			return r;
		}
	}
	if(!count)return 0;
	if((size_t)count>SIZE_MAX/sizeof(*reboot->modes))return ENOMEM;
	reboot->modes=zalloc(count*sizeof(*reboot->modes));
	if(!reboot->modes)return ENOMEM;
	fdt_for_each_property_offset(offset,tree,reboot->dev->of.node){
		property=fdt_get_property_by_offset(tree,offset,&length);
		if(!property||nvmem_reboot_parse_property(tree,property,&reboot->modes[index].name,&reboot->modes[index].magic)!=0)continue;
		if(++index==count)break;
	}
	reboot->mode_count=index;
	return 0;
}

static const nvmem_reboot_mode_entry*nvmem_reboot_find_mode(nvmem_reboot_mode*reboot,const void*argument,size_t length){
	char command[NVMEM_REBOOT_COMMAND_MAX+1U];
	const char*input=argument;
	const char*end;
	size_t command_length;
	if(!input){
		input="normal";
		length=sizeof("normal");
	}
	end=memchr(input,'\0',length);
	command_length=end?(size_t)(end-input):length;
	if(command_length>NVMEM_REBOOT_COMMAND_MAX)return NULL;
	memcpy(command,input,command_length);
	command[command_length]='\0';
	for(unsigned i=0;i<reboot->mode_count;i++)
		if(!strcmp(reboot->modes[i].name,command))return &reboot->modes[i];
	for(size_t i=0;i<command_length;i++)
		if(command[i]==' '||command[i]==','||command[i]=='/')command[i]='-';
	for(unsigned i=0;i<reboot->mode_count;i++)
		if(!strcmp(reboot->modes[i].name,command))return &reboot->modes[i];
	return NULL;
}

static int nvmem_reboot_write(nvmem_reboot_mode*reboot,uint32_t magic){
	if(unlikely(!reboot||!reboot->cell||!reboot->cell_size||reboot->cell_size>sizeof(magic)))return EINVAL;
	return nvmem_cell_write(reboot->cell,&magic,reboot->cell_size);
}

static void nvmem_reboot_notify(kern_reboot_notify_data*notify){
	nvmem_reboot_mode*reboot=notify?notify->data:NULL;
	const nvmem_reboot_mode_entry*mode;
	int r;
	if(unlikely(!reboot||(notify->mode!=REBOOT_REBOOT_COLD&&notify->mode!=REBOOT_REBOOT_WARM)))return;
	mode=nvmem_reboot_find_mode(reboot,notify->arg,notify->len);
	if (!mode && notify->fallback)
		mode = nvmem_reboot_find_mode(reboot, notify->fallback, strlen(notify->fallback));
	if (!mode || (!mode->magic && !notify->fallback))
		return;
	if((r=nvmem_reboot_write(reboot,mode->magic))!=0)
		dev_err(reboot->dev,"failed to store reboot mode %s: %s",mode->name,strerror(r));
}

static void nvmem_reboot_release(nvmem_reboot_mode*reboot){
	if(!reboot)return;
	if(reboot->cell)nvmem_cell_put(reboot->cell);
	reboot->cell=NULL;
	free(reboot->modes);
	reboot->modes=NULL;
	reboot->mode_count=0;
	reboot->cell_size=0;
}

static int nvmem_reboot_probe(device*dev){
	const nvmem_reboot_binding*binding;
	nvmem_reboot_mode*reboot;
	int r;
	if(unlikely(!dev||!(reboot=dev->data)))return EINVAL;
	reboot->dev=dev;
	binding=dev->of.match?dev->of.match->data:NULL;
	if(!(reboot->cell=nvmem_cell_get(dev,binding?binding->cell:"reboot-mode")))
		return errno?:EPROBE_DEFER;
	reboot->cell_size=nvmem_cell_size(reboot->cell);
	if(!reboot->cell_size||reboot->cell_size>sizeof(uint32_t)){
		r=EINVAL;
		dev_err(dev,"reboot-mode cell must be 1 to 4 bytes");
		goto fail;
	}
	if(binding){
		if(!(reboot->modes=malloc(binding->count*sizeof(*reboot->modes)))){
			r=ENOMEM;
			goto fail;
		}
		memcpy(reboot->modes,binding->modes,binding->count*sizeof(*reboot->modes));
		reboot->mode_count=binding->count;
	}else if((r=nvmem_reboot_load_modes(reboot))!=0)goto fail;
	if((r=kern_reboot_notify_register(REBOOT_PRIO_EARLY,nvmem_reboot_notify,reboot))!=0)goto fail;
	reboot->notifier_registered=true;
	dev_info(dev,"NVMEM reboot mode (%u mode%s, %u-byte cell)",reboot->mode_count,reboot->mode_count==1?"":"s",(unsigned)reboot->cell_size);
	return 0;
fail:
	nvmem_reboot_release(reboot);
	return r;
}

static int nvmem_reboot_remove(device*dev){
	nvmem_reboot_mode*reboot;
	int r;
	if(unlikely(!dev||!(reboot=dev->data)))return EINVAL;
	if(reboot->notifier_registered){
		r=kern_reboot_notify_unregister(REBOOT_PRIO_EARLY,nvmem_reboot_notify,reboot);
		if(r&&r!=ENOENT)return r;
		reboot->notifier_registered=false;
	}
	nvmem_reboot_release(reboot);
	return 0;
}

static const of_match nvmem_reboot_matches[]={
	{"nvmem-reboot-mode",NULL},
	{"qcom,reboot-reason",&qcom_reboot_reason_binding},
	{NULL,NULL},
};

static driver nvmem_reboot_driver={
	.id="nvmem-reboot-mode",
	.name="NVMEM reboot mode",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(nvmem_reboot_mode),
	.probe=nvmem_reboot_probe,
	.remove=nvmem_reboot_remove,
	.of=(of_match*)nvmem_reboot_matches,
};
REGISTER_DRIVER(nvmem_reboot_driver);

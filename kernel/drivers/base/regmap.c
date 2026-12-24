/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Register map and device-tree syscon support.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/regmap.h>

static spinlock regmap_registry_lock=spinlock_initiator;
static regmap*regmaps;

static bool config_valid(const regmap_config*config){
	if(!config)return false;
	if(config->reg_bits!=8&&config->reg_bits!=16&&config->reg_bits!=32)return false;
	if(config->val_bits!=8&&config->val_bits!=16&&config->val_bits!=32)return false;
	return config->reg_stride!=0;
}

static regmap*regmap_alloc(device*dev,const regmap_config*config){
	regmap*map;
	if(unlikely(!dev||!config_valid(config)))EPRET(EINVAL);
	if(unlikely(!(map=zalloc(sizeof(*map)))))EPRET(ENOMEM);
	map->dev=dev,map->config=*config;
	mutex_init(&map->lock,"regmap");
	spinlock_init(&map->fast_lock);
	map->fast=config->fast_io;
	return map;
}

/* MMIO and fast_io maps never sleep, so hardware-lock and IRQ paths may use them. */
static uintn_t map_lock(regmap*map){
	if(map->fast)return spinlock_lock_irqsave(&map->fast_lock);
	mutex_lock_uninterruptible(&map->lock);
	return 0;
}

static void map_unlock(regmap*map,uintn_t flags){
	if(map->fast){
		spinlock_unlock_irqrestore(&map->fast_lock,flags);
		return;
	}
	mutex_unlock(&map->lock);
}

static int regmap_register(regmap*map){
	regmap*it;
	spinlock_lock(&regmap_registry_lock);
	for(it=regmaps;it;it=it->next)if(it==map||it->dev==map->dev)break;
	if(it){
		spinlock_unlock(&regmap_registry_lock);
		return EEXIST;
	}
	map->next=regmaps,regmaps=map,map->registered=true;
	spinlock_unlock(&regmap_registry_lock);
	return 0;
}

regmap*regmap_init(
	device*dev,const regmap_bus*bus,void*context,const regmap_config*config
){
	regmap*map;
	int r;
	if(unlikely(!bus||!bus->read||!bus->write||!context))EPRET(EINVAL);
	if(!(map=regmap_alloc(dev,config)))return NULL;
	map->bus=bus,map->context=context;
	if((r=regmap_register(map))!=0){
		free(map);
		EPRET(r);
	}
	errno=0;
	return map;
}

regmap*regmap_init_mmio(
	device*dev,void*base,size_t size,const regmap_config*config
){
	regmap*map;
	int r;
	if(unlikely(!base||!size))EPRET(EINVAL);
	if(!(map=regmap_alloc(dev,config)))return NULL;
	map->mmio=base,map->mmio_size=size;
	map->fast=true;
	if(!map->config.max_register&&size>=map->config.reg_stride)
		map->config.max_register=(uint32_t)(size-map->config.reg_stride);
	if((r=regmap_register(map))!=0){
		free(map);
		EPRET(r);
	}
	errno=0;
	return map;
}

int regmap_exit(regmap*map){
	regmap**at;
	if(unlikely(!map))return EINVAL;
	spinlock_lock(&regmap_registry_lock);
	for(at=&regmaps;*at&&*at!=map;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&regmap_registry_lock);
		return ENOENT;
	}
	*at=map->next,map->next=NULL,map->registered=false;
	spinlock_unlock(&regmap_registry_lock);
	free(map);
	return 0;
}

static int check_register(regmap*map,uint32_t reg){
	unsigned bytes;
	if(unlikely(!map||!map->registered))return EINVAL;
	if(reg%map->config.reg_stride)return EINVAL;
	bytes=map->config.val_bits/8;
	if(reg>map->config.max_register)return ERANGE;
	if(map->mmio&&(reg>map->mmio_size||bytes>map->mmio_size-reg))return ERANGE;
	return 0;
}

static int read_locked(regmap*map,uint32_t reg,uint32_t*value){
	int r;
	if(unlikely(!value))return EINVAL;
	if((r=check_register(map,reg))!=0)return r;
	if(map->bus)return map->bus->read(map->context,reg,value);
	switch(map->config.val_bits){
		case 8:*value=mmio_read8(map->mmio+reg);break;
		case 16:*value=mmio_read16(map->mmio+reg);break;
		case 32:*value=mmio_read32(map->mmio+reg);break;
		default:return EINVAL;
	}
	return 0;
}

static int write_locked(regmap*map,uint32_t reg,uint32_t value){
	int r;
	if((r=check_register(map,reg))!=0)return r;
	if(map->config.val_bits<32&&value>=BIT(map->config.val_bits))return ERANGE;
	if(map->bus)return map->bus->write(map->context,reg,value);
	switch(map->config.val_bits){
		case 8:mmio_write8(map->mmio+reg,(uint8_t)value);break;
		case 16:mmio_write16(map->mmio+reg,(uint16_t)value);break;
		case 32:mmio_write32(map->mmio+reg,value);break;
		default:return EINVAL;
	}
	return 0;
}

int regmap_read(regmap*map,uint32_t reg,uint32_t*value){
	uintn_t flags;
	int r;
	if(unlikely(!map))return EINVAL;
	flags=map_lock(map);
	r=read_locked(map,reg,value);
	map_unlock(map,flags);
	return r;
}

int regmap_write(regmap*map,uint32_t reg,uint32_t value){
	uintn_t flags;
	int r;
	if(unlikely(!map))return EINVAL;
	flags=map_lock(map);
	r=write_locked(map,reg,value);
	map_unlock(map,flags);
	return r;
}

static int update_bits(regmap *map, uint32_t reg, uint32_t mask, uint32_t value,
		       bool force)
{
	uint32_t old, new_value;
	uintn_t flags;
	int r;

	if (!map)
		return EINVAL;
	flags = map_lock(map);
	r = read_locked(map, reg, &old);
	if (!r) {
		new_value = (old & ~mask) | (value & mask);
		if (force || new_value != old)
			r = write_locked(map, reg, new_value);
	}
	map_unlock(map, flags);
	return r;
}

int regmap_update_bits(regmap *map, uint32_t reg, uint32_t mask, uint32_t value)
{
	return update_bits(map, reg, mask, value, false);
}

int regmap_write_bits(regmap *map, uint32_t reg, uint32_t mask, uint32_t value)
{
	return update_bits(map, reg, mask, value, true);
}

int regmap_set_bits(regmap*map,uint32_t reg,uint32_t bits){
	return regmap_update_bits(map,reg,bits,bits);
}

int regmap_clear_bits(regmap*map,uint32_t reg,uint32_t bits){
	return regmap_update_bits(map,reg,bits,0);
}

int regmap_bulk_read(regmap*map,uint32_t reg,void*values,size_t count){
	uint8_t*out=values;
	uint32_t value;
	uintn_t flags;
	size_t i,bytes;
	int r=0;
	if(unlikely(!map||(!values&&count)))return EINVAL;
	bytes=map->config.val_bits/8;
	flags=map_lock(map);
	for(i=0;i<count;i++,reg+=map->config.reg_stride){
		if((r=read_locked(map,reg,&value))!=0)break;
		memcpy(out+i*bytes,&value,bytes);
	}
	map_unlock(map,flags);
	return r;
}

int regmap_bulk_write(regmap*map,uint32_t reg,const void*values,size_t count){
	const uint8_t*in=values;
	uint32_t value;
	uintn_t flags;
	size_t i,bytes;
	int r=0;
	if(unlikely(!map||(!values&&count)))return EINVAL;
	bytes=map->config.val_bits/8;
	flags=map_lock(map);
	for(i=0;i<count;i++,reg+=map->config.reg_stride){
		value=0;
		memcpy(&value,in+i*bytes,bytes);
		if((r=write_locked(map,reg,value))!=0)break;
	}
	map_unlock(map,flags);
	return r;
}

regmap*regmap_lookup_by_device(device*dev){
	regmap*map;
	if(unlikely(!dev))EPRET(EINVAL);
	spinlock_lock(&regmap_registry_lock);
	for(map=regmaps;map;map=map->next)
		if(map->registered&&map->dev==dev)break;
	spinlock_unlock(&regmap_registry_lock);
	if(!map)EPRET(EPROBE_DEFER);
	errno=0;
	return map;
}

regmap*syscon_node_to_regmap(of_node*node){
	device*dev;
	if(unlikely(!node||!of_node_get_fdt(node)))EPRET(EINVAL);
	dev=device_find_owner_by_node(of_node_get_fdt(node),node->node);
	if(!dev||dev->status!=DEVICE_STARTED)EPRET(EPROBE_DEFER);
	return regmap_lookup_by_device(dev);
}

regmap*syscon_regmap_lookup_by_phandle(device*consumer,const char*property){
	of_phandle_args args;
	int r;
	if(unlikely(!consumer||!property||!*property))EPRET(EINVAL);
	r=of_parse_phandle_with_fixed_args(&consumer->of,property,0,0,&args);
	if(r)EPRET(r);
	return syscon_node_to_regmap(&args.node);
}

static int syscon_probe(device*dev){
	regmap_config config={
		.reg_bits=32,
		.val_bits=32,
		.reg_stride=4,
	};
	regmap**slot;
	device_mem*mem;
	if(unlikely(!dev||!(slot=dev->data)||(mem=dev->res)==NULL))return EINVAL;
	if(mem->length>SIZE_MAX)return EOVERFLOW;
	*slot=regmap_init_mmio(dev,(void*)(uintptr_t)mem->base,(size_t)mem->length,&config);
	return *slot?0:(errno?:ENOMEM);
}

static of_match syscon_of_match[]={
	{"syscon",NULL},
	{NULL,NULL},
};

static driver syscon_driver={
	.id="syscon",
	.name="System Controller Register Map",
	.type=DRIVER_BUS,
	.data_size=sizeof(regmap*),
	.of=syscon_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
	.probe=syscon_probe,
};

REGISTER_DRIVER(syscon_driver);

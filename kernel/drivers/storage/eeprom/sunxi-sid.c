/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Allwinner Security ID NVMEM provider, adapted from Linux sunxi_sid.c.
 */

#define TAG "sunxi-sid"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/storage/eeprom.h>

#define SUN8I_SID_PRCTL          0x40U
#define SUN8I_SID_RDKEY          0x60U
#define SUN8I_SID_OFFSET_MASK    0x1ffU
#define SUN8I_SID_OFFSET_SHIFT   16U
#define SUN8I_SID_OP_LOCK        (0xacU<<8)
#define SUN8I_SID_READ           BIT(1)
#define SUN8I_SID_POLL_COUNT     2500U

typedef struct sunxi_sid_cfg{
	uint16_t value_offset;
	uint16_t size;
	bool register_readout;
}sunxi_sid_cfg;

typedef struct sunxi_sid{
	device*dev;
	uint8_t*base;
	const sunxi_sid_cfg*cfg;
	eeprom_device eeprom;
}sunxi_sid;

static int sunxi_sid_read_direct(eeprom_device*eeprom,uint32_t offset,void*buffer,size_t bytes){
	sunxi_sid*sid=eeprom?eeprom->priv:NULL;
	uint8_t*out=buffer;
	if(unlikely(!sid||(!out&&bytes)))return EINVAL;
	while(bytes){
		uint32_t aligned=offset&~UINT32_C(3);
		uint32_t value=mmio_read32(sid->base+sid->cfg->value_offset+aligned);
		unsigned skip=offset&3U;
		size_t take=MIN(bytes,(size_t)(sizeof(value)-skip));
		memcpy(out,(uint8_t*)&value+skip,take);
		offset+=(uint32_t)take,out+=take,bytes-=take;
	}
	return 0;
}

static int sun8i_sid_read_word(sunxi_sid*sid,uint32_t offset,uint32_t*out){
	uint32_t control,value;
	control=((offset&SUN8I_SID_OFFSET_MASK)<<SUN8I_SID_OFFSET_SHIFT)|
		SUN8I_SID_OP_LOCK|SUN8I_SID_READ;
	mmio_write32(sid->base+SUN8I_SID_PRCTL,control);
	for(unsigned i=0;i<SUN8I_SID_POLL_COUNT;i++){
		value=mmio_read32(sid->base+SUN8I_SID_PRCTL);
		if(!(value&SUN8I_SID_READ)){
			if(out)*out=mmio_read32(sid->base+SUN8I_SID_RDKEY);
			mmio_write32(sid->base+SUN8I_SID_PRCTL,0);
			return 0;
		}
		usleep(100);
	}
	mmio_write32(sid->base+SUN8I_SID_PRCTL,0);
	return ETIMEDOUT;
}

static int sunxi_sid_read_register(eeprom_device*eeprom,uint32_t offset,void*buffer,size_t bytes){
	sunxi_sid*sid=eeprom?eeprom->priv:NULL;
	uint8_t*out=buffer;
	int r;
	if(unlikely(!sid||(!out&&bytes)))return EINVAL;
	while(bytes){
		uint32_t aligned=offset&~UINT32_C(3),value;
		unsigned skip=offset&3U;
		size_t take=MIN(bytes,(size_t)(sizeof(value)-skip));
		if((r=sun8i_sid_read_word(sid,aligned,&value))!=0)return r;
		memcpy(out,(uint8_t*)&value+skip,take);
		offset+=(uint32_t)take,out+=take,bytes-=take;
	}
	return 0;
}

static const eeprom_ops sunxi_sid_direct_ops={.read=sunxi_sid_read_direct};
static const eeprom_ops sunxi_sid_register_ops={.read=sunxi_sid_read_register};

static int sunxi_sid_probe(device*dev){
	sunxi_sid*sid;
	uint64_t required;
	int r;
	if(unlikely(!dev||!(sid=dev->data)||!dev->res||dev->res->next||!dev->of.match||!(sid->cfg=dev->of.match->data)))return ENODEV;
	required=sid->cfg->register_readout?
		SUN8I_SID_RDKEY+sizeof(uint32_t):
		(uint64_t)sid->cfg->value_offset+sid->cfg->size;
	if(dev->res->length<required)return ERANGE;
	sid->dev=dev,sid->base=(uint8_t*)(uintn_t)dev->res->base;
	sid->eeprom=(eeprom_device){
		.name=dev->id,
		.dev=dev,
		.ops=sid->cfg->register_readout?&sunxi_sid_register_ops:
			&sunxi_sid_direct_ops,
		.priv=sid,
		.size=sid->cfg->size,
		.write_size=sizeof(uint32_t),
		.read_only=true,
	};
	if((r=eeprom_register_device(&sid->eeprom))!=0)return r;
	dev_info(
		dev,
		"Allwinner SID NVMEM provider (%u bytes%s)",
		sid->cfg->size,
		sid->cfg->register_readout?", register readout":""
	);
	return 0;
}

static int sunxi_sid_remove(device*dev){
	sunxi_sid*sid=dev?dev->data:NULL;
	if(!sid||!sid->eeprom.registered)return 0;
	return eeprom_unregister_device(&sid->eeprom);
}

static const sunxi_sid_cfg sun4i_a10_cfg={.size=0x10};
static const sunxi_sid_cfg sun7i_a20_cfg={.size=0x200};
static const sunxi_sid_cfg sun8i_h3_cfg={.value_offset=0x200,.size=0x100,.register_readout=true};
static const sunxi_sid_cfg sun50i_a64_cfg={.value_offset=0x200,.size=0x100};
static const sunxi_sid_cfg sun50i_h6_cfg={.value_offset=0x200,.size=0x200};

static const of_match sunxi_sid_matches[]={
	{"allwinner,sun4i-a10-sid",&sun4i_a10_cfg},
	{"allwinner,sun7i-a20-sid",&sun7i_a20_cfg},
	{"allwinner,sun8i-a83t-sid",&sun50i_a64_cfg},
	{"allwinner,sun8i-h3-sid",&sun8i_h3_cfg},
	{"allwinner,sun20i-d1-sid",&sun50i_a64_cfg},
	{"allwinner,sun50i-a64-sid",&sun50i_a64_cfg},
	{"allwinner,sun50i-a100-sid",&sun50i_a64_cfg},
	{"allwinner,sun50i-h5-sid",&sun50i_a64_cfg},
	{"allwinner,sun50i-h6-sid",&sun50i_h6_cfg},
	{"allwinner,sun50i-h616-sid",&sun50i_a64_cfg},
	{"allwinner,sun55i-a523-sid",&sun50i_a64_cfg},
	{NULL,NULL},
};

static driver sunxi_sid_driver={
	.id="sunxi-sid",
	.name="Allwinner Security ID NVMEM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sunxi_sid),
	.probe=sunxi_sid_probe,
	.remove=sunxi_sid_remove,
	.of=(of_match*)sunxi_sid_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(sunxi_sid_driver);

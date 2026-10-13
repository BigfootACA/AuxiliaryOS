/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner SRAM/system-control regmap provider, based on Linux sunxi_sram.c. */

#define TAG "sunxi-sram"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/regmap.h>

#define SUNXI_SRAM_THS_OFFSET_REG 0x000U
#define SUNXI_SRAM_EMAC_CLOCK_REG 0x030U
#define SUNXI_SYS_LDO_CTRL_REG    0x150U

typedef struct sunxi_sram_variant{
	uint8_t emac_clocks;
	bool has_ldo_control;
	bool has_ths_offset;
}sunxi_sram_variant;

typedef struct sunxi_sram{
	device*dev;
	const sunxi_sram_variant*variant;
	regmap*map;
}sunxi_sram;

static size_t sunxi_sram_required(const sunxi_sram_variant*variant){
	size_t required=sizeof(uint32_t);
	if(variant->emac_clocks)
		required=MAX(required,(size_t)SUNXI_SRAM_EMAC_CLOCK_REG+(size_t)variant->emac_clocks*sizeof(uint32_t));
	if(variant->has_ldo_control)
		required=MAX(required,(size_t)SUNXI_SYS_LDO_CTRL_REG+sizeof(uint32_t));
	if(variant->has_ths_offset)
		required=MAX(required,(size_t)SUNXI_SRAM_THS_OFFSET_REG+sizeof(uint32_t));
	return required;
}

static int sunxi_sram_probe(device*dev){
	sunxi_sram*sram;
	regmap_config config={
		.reg_bits=32,
		.val_bits=32,
		.reg_stride=4,
		.fast_io=true,
	};
	size_t length,required;
	if(unlikely(!dev||!(sram=dev->data)||!dev->res||!dev->of.match))return ENODEV;
	sram->variant=dev->of.match->data;
	if(unlikely(!sram->variant))return ENODEV;
	if(dev->res->length>SIZE_MAX)return EOVERFLOW;
	length=(size_t)dev->res->length;
	required=sunxi_sram_required(sram->variant);
	if(length<required)return ERANGE;
	if(length-sizeof(uint32_t)>UINT32_MAX)
		config.max_register=UINT32_MAX&~UINT32_C(3);
	else config.max_register=(uint32_t)(length-sizeof(uint32_t));
	sram->dev=dev;
	sram->map=regmap_init_mmio(dev,(void*)(uintptr_t)dev->res->base,length,&config);
	if(!sram->map)return errno?:ENOMEM;
	dev_info(
		dev,
		"Allwinner system control (%u EMAC register%s%s%s)",
		sram->variant->emac_clocks,
		sram->variant->emac_clocks==1?"":"s",
		sram->variant->has_ths_offset?", THS offset":"",
		sram->variant->has_ldo_control?", LDO control":""
	);
	return 0;
}

static int sunxi_sram_remove(device*dev){
	sunxi_sram*sram=dev?dev->data:NULL;
	int r;
	if(unlikely(!sram||sram->dev!=dev))return EINVAL;
	if(!sram->map)return 0;
	if((r=regmap_exit(sram->map))!=0)return r;
	sram->map=NULL;
	return 0;
}

static const sunxi_sram_variant sun4i_a10_variant={0};
static const sunxi_sram_variant sun8i_h3_variant={.emac_clocks=1};
static const sunxi_sram_variant sun20i_d1_variant={
	.emac_clocks=1,
	.has_ldo_control=true,
};
static const sunxi_sram_variant sun50i_a64_variant={.emac_clocks=1};
static const sunxi_sram_variant sun50i_h616_variant={
	.emac_clocks=2,
	.has_ths_offset=true,
};
static const sunxi_sram_variant sun55i_a523_variant={.emac_clocks=2};

static const of_match sunxi_sram_matches[]={
	{"allwinner,sun4i-a10-sram-controller",&sun4i_a10_variant},
	{"allwinner,sun4i-a10-system-control",&sun4i_a10_variant},
	{"allwinner,sun5i-a13-system-control",&sun4i_a10_variant},
	{"allwinner,sun8i-a23-system-control",&sun4i_a10_variant},
	{"allwinner,sun8i-h3-system-control",&sun8i_h3_variant},
	{"allwinner,sun20i-d1-system-control",&sun20i_d1_variant},
	{"allwinner,sun50i-a64-sram-controller",&sun50i_a64_variant},
	{"allwinner,sun50i-a64-system-control",&sun50i_a64_variant},
	{"allwinner,sun50i-h5-system-control",&sun50i_a64_variant},
	{"allwinner,sun50i-h616-system-control",&sun50i_h616_variant},
	{"allwinner,sun55i-a523-system-control",&sun55i_a523_variant},
	{NULL,NULL},
};

static driver sunxi_sram_driver={
	.id="sunxi-sram",
	.name="Allwinner SRAM/system control",
	.type=DRIVER_BUS,
	.data_size=sizeof(sunxi_sram),
	.probe=sunxi_sram_probe,
	.remove=sunxi_sram_remove,
	.of=(of_match*)sunxi_sram_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(sunxi_sram_driver);

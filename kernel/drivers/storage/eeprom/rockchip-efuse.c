/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip eFuse NVMEM provider, based on Linux rockchip-efuse.c. */

#define TAG "rockchip-efuse"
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
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/storage/eeprom.h>

#define EFUSE_CTRL              0x0000U
#define EFUSE_DOUT              0x0004U
#define RK3288_A_SHIFT          6U
#define RK3288_A_MASK           0x3ffU
#define RK3288_PGENB            BIT(3)
#define RK3288_LOAD             BIT(2)
#define RK3288_STROBE           BIT(1)
#define RK3288_CSB              BIT(0)

#define RK3328_SECURE_SIZE      96U
#define RK3328_INT_STATUS       0x0018U
#define RK3328_DOUT             0x0020U
#define RK3328_AUTO_CTRL        0x0024U
#define RK3328_INT_FINISH       BIT(0)
#define RK3328_AUTO_ENB         BIT(0)
#define RK3328_AUTO_RD          BIT(1)

#define RK3399_A_SHIFT          16U
#define RK3399_A_MASK           0x3ffU
#define RK3399_WORD_SIZE        4U
#define RK3399_STROBSFTSEL      BIT(9)
#define RK3399_RSB              BIT(7)
#define RK3399_PD               BIT(5)
#define RK3399_PGENB            BIT(3)
#define RK3399_LOAD             BIT(2)
#define RK3399_STROBE           BIT(1)
#define RK3399_CSB              BIT(0)

typedef struct rockchip_efuse rockchip_efuse;
typedef int(*efuse_read_fn)(
	rockchip_efuse*efuse,uint32_t offset,void*buffer,size_t bytes
);

typedef struct rockchip_efuse_data{
	efuse_read_fn read;
	uint8_t register_size;
}rockchip_efuse_data;

struct rockchip_efuse{
	device*dev;
	uint8_t*base;
	clk*clock;
	efuse_read_fn read;
	eeprom_device eeprom;
};

static inline uint32_t efuse_readl(rockchip_efuse*efuse,unsigned offset){
	return mmio_read32(efuse->base+offset);
}
static inline void efuse_writel(rockchip_efuse*efuse,unsigned offset,uint32_t v){
	mmio_write32(efuse->base+offset,v);
}

static int rk3288_efuse_read(
	rockchip_efuse*efuse,uint32_t offset,void*buffer,size_t bytes
){
	uint8_t*out=buffer;
	uint32_t control;
	efuse_writel(efuse,EFUSE_CTRL,RK3288_LOAD|RK3288_PGENB);
	usleep(1);
	while(bytes--){
		control=efuse_readl(efuse,EFUSE_CTRL);
		control&=~(RK3288_A_MASK<<RK3288_A_SHIFT);
		control|=(offset++&RK3288_A_MASK)<<RK3288_A_SHIFT;
		efuse_writel(efuse,EFUSE_CTRL,control);
		usleep(1);
		efuse_writel(efuse,EFUSE_CTRL,control|RK3288_STROBE);
		usleep(1);
		*out++=mmio_read8(efuse->base+EFUSE_DOUT);
		efuse_writel(efuse,EFUSE_CTRL,control&~RK3288_STROBE);
		usleep(1);
	}
	efuse_writel(efuse,EFUSE_CTRL,RK3288_PGENB|RK3288_CSB);
	return 0;
}

static int rk3328_efuse_read(
	rockchip_efuse*efuse,uint32_t offset,void*buffer,size_t bytes
){
	uint32_t start,end,byte_offset,words;
	uint8_t*temporary,*out=buffer;
	int r=0;
	offset+=RK3328_SECURE_SIZE;
	start=offset/RK3399_WORD_SIZE;
	end=(offset+(uint32_t)bytes+RK3399_WORD_SIZE-1U)/RK3399_WORD_SIZE;
	byte_offset=offset%RK3399_WORD_SIZE,words=end-start;
	if(unlikely(!(temporary=zalloc((size_t)words*RK3399_WORD_SIZE))))return ENOMEM;
	for(uint32_t i=0;i<words;i++){
		uint32_t value,status=0;
		efuse_writel(efuse,RK3328_AUTO_CTRL,RK3328_AUTO_RD|RK3328_AUTO_ENB|((start++&RK3399_A_MASK)<<RK3399_A_SHIFT));
		for(unsigned retry=0;retry<10000U;retry++){
			usleep(1),status=efuse_readl(efuse,RK3328_INT_STATUS);
			if(status&RK3328_INT_FINISH)break;
		}
		if(!(status&RK3328_INT_FINISH)){
			r=ETIMEDOUT;
			break;
		}
		value=efuse_readl(efuse,RK3328_DOUT);
		efuse_writel(efuse,RK3328_INT_STATUS,RK3328_INT_FINISH);
		memcpy(temporary+(size_t)i*RK3399_WORD_SIZE,&value,sizeof(value));
	}
	if(!r)memcpy(out,temporary+byte_offset,bytes);
	free(temporary);
	return r;
}

static int rk3399_efuse_read(
	rockchip_efuse*efuse,uint32_t offset,void*buffer,size_t bytes
){
	uint32_t start,end,byte_offset,words,control;
	uint8_t*temporary;
	start=offset/RK3399_WORD_SIZE;
	end=(offset+(uint32_t)bytes+RK3399_WORD_SIZE-1U)/RK3399_WORD_SIZE;
	byte_offset=offset%RK3399_WORD_SIZE,words=end-start;
	if(unlikely(!(temporary=zalloc((size_t)words*RK3399_WORD_SIZE))))return ENOMEM;
	control=RK3399_LOAD|RK3399_PGENB|RK3399_STROBSFTSEL|RK3399_RSB;
	efuse_writel(efuse,EFUSE_CTRL,control);
	usleep(1);
	for(uint32_t i=0;i<words;i++){
		uint32_t value;
		control|=RK3399_STROBE|((start++&RK3399_A_MASK)<<RK3399_A_SHIFT);
		efuse_writel(efuse,EFUSE_CTRL,control);
		usleep(1);
		value=efuse_readl(efuse,EFUSE_DOUT);
		control&=~(RK3399_STROBE|(RK3399_A_MASK<<RK3399_A_SHIFT));
		efuse_writel(efuse,EFUSE_CTRL,control);
		usleep(1);
		memcpy(temporary+(size_t)i*RK3399_WORD_SIZE,&value,sizeof(value));
	}
	efuse_writel(efuse,EFUSE_CTRL,RK3399_PD|RK3399_CSB);
	memcpy(buffer,temporary+byte_offset,bytes);
	free(temporary);
	return 0;
}

static int efuse_eeprom_read(
	eeprom_device*eeprom,uint32_t offset,void*buffer,size_t bytes
){
	rockchip_efuse*efuse=eeprom->priv;
	int r;
	if(unlikely(!efuse||!efuse->read))return EINVAL;
	if((r=clk_prepare_enable(efuse->clock))!=0)return r;
	r=efuse->read(efuse,offset,buffer,bytes);
	clk_disable_unprepare(efuse->clock);
	return r;
}

static const eeprom_ops efuse_ops={.read=efuse_eeprom_read};

static const rockchip_efuse_data rk3288_efuse_data={
	.read=rk3288_efuse_read,
	.register_size=0x08,
};
static const rockchip_efuse_data rk3328_efuse_data={
	.read=rk3328_efuse_read,
	.register_size=0x28,
};
static const rockchip_efuse_data rk3399_efuse_data={
	.read=rk3399_efuse_read,
	.register_size=0x08,
};

static of_match efuse_matches[]={
	{"rockchip,rockchip-efuse",&rk3288_efuse_data},
	{"rockchip,rk3066a-efuse",&rk3288_efuse_data},
	{"rockchip,rk3188-efuse",&rk3288_efuse_data},
	{"rockchip,rk3228-efuse",&rk3288_efuse_data},
	{"rockchip,rk3288-efuse",&rk3288_efuse_data},
	{"rockchip,rk3368-efuse",&rk3288_efuse_data},
	{"rockchip,rk3328-efuse",&rk3328_efuse_data},
	{"rockchip,rk3399-efuse",&rk3399_efuse_data},
	{NULL,NULL},
};

static int efuse_probe(device*dev){
	rockchip_efuse*efuse;
	const rockchip_efuse_data*variant;
	uint32_t size;
	int r;
	if(unlikely(!dev||!(efuse=dev->data)||!dev->res||!dev->of.match||!dev->of.match->data))RET(ENODEV);
	variant=dev->of.match->data;
	if(unlikely(!variant->read||dev->res->length<variant->register_size))
		RET(ENODEV);
	efuse->dev=dev,efuse->base=(uint8_t*)(uintptr_t)dev->res->base;
	efuse->read=variant->read;
	efuse->clock=clk_get(dev,"pclk_efuse");
	if(!efuse->clock){
		efuse->clock=clk_get_index(dev,0);
		if(!efuse->clock)return errno?:EPROBE_DEFER;
	}
	if(of_read_u32(&dev->of,"rockchip,efuse-size",&size)!=0){
		if(dev->res->length>UINT32_MAX){
			r=EOVERFLOW;
			goto fail;
		}
		size=(uint32_t)dev->res->length;
	}
	if(!size){
		r=EINVAL;
		goto fail;
	}
	efuse->eeprom=(eeprom_device){
		.name=dev->id,
		.dev=dev,
		.ops=&efuse_ops,
		.priv=efuse,
		.size=size,
		.write_size=1,
		.read_only=true,
	};
	if((r=eeprom_register_device(&efuse->eeprom))!=0)goto fail;
	dev_info(dev,"Rockchip eFuse (%u readable bytes)",size);
	return 0;
fail:
	clk_put(efuse->clock),efuse->clock=NULL;
	return r;
}

static int efuse_remove(device*dev){
	rockchip_efuse*efuse=dev?dev->data:NULL;
	int r;
	if(unlikely(!efuse))return 0;
	if(efuse->eeprom.registered&&(r=eeprom_unregister_device(&efuse->eeprom))!=0)return r;
	if(efuse->clock)clk_put(efuse->clock),efuse->clock=NULL;
	return 0;
}

static driver efuse_driver={
	.id="rockchip-efuse",
	.name="Rockchip eFuse NVMEM",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_efuse),
	.probe=efuse_probe,
	.remove=efuse_remove,
	.of=efuse_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(efuse_driver);

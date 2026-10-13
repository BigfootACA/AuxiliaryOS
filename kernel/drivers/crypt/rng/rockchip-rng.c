/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip true RNG, based on Linux drivers/char/hw_random/rockchip-rng.c. */

#define TAG "rockchip-rng"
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
#include<kernel/soc/reset.h>
#include<kernel/crypt/hwrng.h>

#define RK_RNG_MAX_CLOCKS       4U
#define RK_RNG_MAX_BYTES        32U
#define RK_RNG_POLL_US          100U
#define RK_RNG_TIMEOUT_US       10000U
#define RK_RNG_SAMPLE_COUNT     1000U
#define RK_RNG_AUTO_RESEED      16000U

#define TRNG_RNG_CTL            0x0400U
#define TRNG_RNG_CTL_LEN_256    (3U<<4)
#define TRNG_RNG_CTL_ENABLE     BIT(1)
#define TRNG_RNG_CTL_START      BIT(0)
#define TRNG_RNG_CTL_MASK       0xffffU
#define TRNG_RNG_SAMPLE_CNT     0x0404U
#define TRNG_RNG_DOUT           0x0410U

#define RKRNG_CTRL              0x0010U
#define RKRNG_CTRL_REQ_TRNG     BIT(4)
#define RKRNG_STATE             0x0014U
#define RKRNG_STATE_TRNG_RDY    BIT(4)
#define RKRNG_DATA0             0x0050U

#define TRNG_V1_CTRL            0x0000U
#define TRNG_V1_CTRL_NOP        0U
#define TRNG_V1_CTRL_RAND       1U
#define TRNG_V1_STAT            0x0004U
#define TRNG_V1_STAT_SEEDED     BIT(9)
#define TRNG_V1_STAT_GENERATING BIT(30)
#define TRNG_V1_STAT_RESEEDING  BIT(31)
#define TRNG_V1_MODE            0x0008U
#define TRNG_V1_MODE_256        BIT(3)
#define TRNG_V1_ISTAT           0x0014U
#define TRNG_V1_ISTAT_RAND_RDY  BIT(0)
#define TRNG_V1_RAND0           0x0020U
#define TRNG_V1_AUTO_RQSTS      0x0060U
#define TRNG_V1_VERSION         0x00f0U
#define TRNG_V1_VERSION_CODE    0x46bcU

typedef enum rk_rng_type{RK_RNG_3568,RK_RNG_3576,RK_RNG_3588}rk_rng_type;
typedef struct rk_rng_data{
	rk_rng_type type;
	unsigned quality;
	bool reset_optional;
	unsigned minimum_size;
}rk_rng_data;

typedef struct rk_rng{
	device*dev;
	uint8_t*base;
	const rk_rng_data*variant;
	clk*clocks[RK_RNG_MAX_CLOCKS];
	unsigned clock_count;
	reset_control*reset;
	hwrng_device rng;
}rk_rng;

static inline uint32_t rng_readl(rk_rng*rng,unsigned offset){
	return mmio_read32(rng->base+offset);
}
static inline void rng_writel(rk_rng*rng,unsigned offset,uint32_t value){
	mmio_write32(rng->base+offset,value);
}
static inline void rk3568_write_ctl(rk_rng*rng,uint32_t value,uint32_t mask){
	rng_writel(rng,TRNG_RNG_CTL,(mask<<16)|value);
}

static int rng_poll(rk_rng*rng,unsigned offset,uint32_t mask,uint32_t expected){
	for(unsigned elapsed=0;elapsed<RK_RNG_TIMEOUT_US;elapsed+=RK_RNG_POLL_US){
		if((rng_readl(rng,offset)&mask)==expected)return 0;
		usleep(RK_RNG_POLL_US);
	}
	return ETIMEDOUT;
}

static void rng_copy_words(rk_rng*rng,unsigned offset,void*buffer,size_t bytes){
	uint8_t*out=buffer;
	while(bytes){
		uint32_t value=rng_readl(rng,offset);
		size_t chunk=MIN(bytes,sizeof(value));
		memcpy(out,&value,chunk),out+=chunk,bytes-=chunk,offset+=4U;
	}
}

static int rk3568_read(rk_rng*rng,void*buffer,size_t maximum,size_t*actual){
	size_t count=MIN(maximum,(size_t)RK_RNG_MAX_BYTES);
	int r;
	rk3568_write_ctl(rng,TRNG_RNG_CTL_START,TRNG_RNG_CTL_START);
	if((r=rng_poll(rng,TRNG_RNG_CTL,TRNG_RNG_CTL_START,0))!=0)return r;
	rng_copy_words(rng,TRNG_RNG_DOUT,buffer,count),*actual=count;
	return 0;
}

static int rk3576_read(rk_rng*rng,void*buffer,size_t maximum,size_t*actual){
	size_t count=MIN(maximum,(size_t)RK_RNG_MAX_BYTES);
	int r;
	rng_writel(rng,RKRNG_CTRL,(RKRNG_CTRL_REQ_TRNG<<16)|RKRNG_CTRL_REQ_TRNG);
	if((r=rng_poll(rng,RKRNG_STATE,RKRNG_STATE_TRNG_RDY,RKRNG_STATE_TRNG_RDY))!=0)return r;
	rng_writel(rng,RKRNG_STATE,RKRNG_STATE_TRNG_RDY);
	rng_copy_words(rng,RKRNG_DATA0,buffer,count),*actual=count;
	return 0;
}

static int rk3588_read(rk_rng*rng,void*buffer,size_t maximum,size_t*actual){
	size_t count=MIN(maximum,(size_t)RK_RNG_MAX_BYTES);
	uint32_t status;
	int r;
	status=rng_readl(rng,TRNG_V1_ISTAT);
	rng_writel(rng,TRNG_V1_ISTAT,status);
	rng_writel(rng,TRNG_V1_MODE,TRNG_V1_MODE_256);
	rng_writel(rng,TRNG_V1_CTRL,TRNG_V1_CTRL_RAND);
	r=rng_poll(rng,TRNG_V1_ISTAT,TRNG_V1_ISTAT_RAND_RDY,TRNG_V1_ISTAT_RAND_RDY);
	status=rng_readl(rng,TRNG_V1_ISTAT);
	if(!r)rng_copy_words(rng,TRNG_V1_RAND0,buffer,count),*actual=count;
	rng_writel(rng,TRNG_V1_ISTAT,status);
	rng_writel(rng,TRNG_V1_CTRL,TRNG_V1_CTRL_NOP);
	return r;
}

static int rockchip_rng_read(
	hwrng_device*core,void*buffer,size_t maximum,size_t*actual
){
	rk_rng*rng=core->private;
	if(unlikely(!rng||!buffer||!actual||!maximum))return EINVAL;
	*actual=0;
	switch(rng->variant->type){
		case RK_RNG_3568:return rk3568_read(rng,buffer,maximum,actual);
		case RK_RNG_3576:return rk3576_read(rng,buffer,maximum,actual);
		case RK_RNG_3588:return rk3588_read(rng,buffer,maximum,actual);
	}
	return ENOTSUP;
}

static const hwrng_ops rockchip_rng_ops={.read=rockchip_rng_read};

static int rng_enable_clocks(rk_rng*rng){
	unsigned i;
	int r;
	for(i=0;i<rng->clock_count;i++)if((r=clk_prepare_enable(rng->clocks[i]))!=0){
		while(i)clk_disable_unprepare(rng->clocks[--i]);
		return r;
	}
	return 0;
}

static int rng_initialize(rk_rng*rng){
	uint32_t mask,status;
	int r;
	if((r=rng_enable_clocks(rng))!=0)return r;
	switch(rng->variant->type){
		case RK_RNG_3568:
			rng_writel(rng,TRNG_RNG_SAMPLE_CNT,RK_RNG_SAMPLE_COUNT);
			rk3568_write_ctl(rng,TRNG_RNG_CTL_LEN_256|TRNG_RNG_CTL_ENABLE,TRNG_RNG_CTL_MASK);
			return 0;
		case RK_RNG_3576:return 0;
		case RK_RNG_3588:
			if(rng_readl(rng,TRNG_V1_VERSION)!=TRNG_V1_VERSION_CODE)
				return EFAULT;
			mask=TRNG_V1_STAT_SEEDED|TRNG_V1_STAT_GENERATING|
				TRNG_V1_STAT_RESEEDING;
			if((r=rng_poll(rng,TRNG_V1_STAT,mask,TRNG_V1_STAT_SEEDED))!=0)
				return r;
			status=rng_readl(rng,TRNG_V1_ISTAT);
			rng_writel(rng,TRNG_V1_ISTAT,status);
			rng_writel(rng,TRNG_V1_AUTO_RQSTS,RK_RNG_AUTO_RESEED/16U);
			return 0;
	}
	return ENOTSUP;
}

static const rk_rng_data rk3568_data={RK_RNG_3568,900,false,0x430};
static const rk_rng_data rk3576_data={RK_RNG_3576,999,true,0x70};
static const rk_rng_data rk3588_data={RK_RNG_3588,999,true,0x100};
static of_match rng_matches[]={
	{"rockchip,rk3568-rng",&rk3568_data},
	{"rockchip,rk3576-rng",&rk3576_data},
	{"rockchip,rk3588-rng",&rk3588_data},
	{NULL,NULL},
};

static void rng_cleanup(rk_rng*rng,bool enabled){
	if(!rng)return;
	if(enabled){
		if(rng->variant&&rng->variant->type==RK_RNG_3568)
			rk3568_write_ctl(rng,0,TRNG_RNG_CTL_MASK);
		for(unsigned i=rng->clock_count;i;i--)
			clk_disable_unprepare(rng->clocks[i-1U]);
	}
	for(unsigned i=0;i<rng->clock_count;i++)
		clk_put(rng->clocks[i]),rng->clocks[i]=NULL;
	rng->clock_count=0;
	reset_control_put(rng->reset),rng->reset=NULL;
}

static int rng_probe(device*dev){
	rk_rng*rng;
	int count,r;
	bool enabled=false;
	if(unlikely(!dev||!(rng=dev->data)||!dev->res||!dev->of.match||!(rng->variant=dev->of.match->data)))RET(ENODEV);
	if(dev->res->length<rng->variant->minimum_size)RET(ERANGE);
	rng->dev=dev,rng->base=(uint8_t*)(uintptr_t)dev->res->base;
	count=of_count_phandle_with_args(&dev->of,"clocks","#clock-cells");
	if(count<=0||count>(int)RK_RNG_MAX_CLOCKS)RET(EINVAL);
	for(int i=0;i<count;i++){
		rng->clocks[i]=clk_get_index(dev,(unsigned)i);
		if(!rng->clocks[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		rng->clock_count++;
	}
	rng->reset=rng->variant->reset_optional?
		reset_control_get_optional(dev,NULL):reset_control_get(dev,NULL);
	if(!rng->reset&&(!rng->variant->reset_optional||errno)){
		r=errno?:ENOENT;goto fail;
	}
	if(rng->reset){
		if((r=reset_control_assert(rng->reset))!=0)goto fail;
		usleep(2);
		if((r=reset_control_deassert(rng->reset))!=0)goto fail;
	}
	if((r=rng_initialize(rng))!=0){
		enabled=true;
		goto fail;
	}
	enabled=true;
	rng->rng=(hwrng_device){
		.name=dev->id,
		.dev=dev,
		.ops=&rockchip_rng_ops,
		.private=rng,
		.quality=rng->variant->quality,
	};
	if((r=hwrng_register(&rng->rng))!=0)goto fail;
	dev_info(dev,"Rockchip TRNG generation %u (quality %u)",rng->variant->type+1U,rng->variant->quality);
	return 0;
fail:
	rng_cleanup(rng,enabled);
	return r;
}

static driver rng_driver={
	.id="rockchip-rng",
	.name="Rockchip true random generator",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rk_rng),
	.probe=rng_probe,
	.of=rng_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(rng_driver);

/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip DDR monitor provider, derived from Linux rockchip-dfi. */

#define TAG "rockchip-dfi"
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
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/devfreq_event.h>
#include<platform.h>

#define DFI_MAX_CHANNELS 4

#define DDRMON_VERSION             0x00
#define DDRMON_CTRL                0x04
#define DDRMON_CTRL_LPDDR5         BIT(6)
#define DDRMON_CTRL_DDR4           BIT(5)
#define DDRMON_CTRL_LPDDR4         BIT(4)
#define DDRMON_CTRL_HARDWARE_EN    BIT(3)
#define DDRMON_CTRL_LPDDR23        BIT(2)
#define DDRMON_CTRL_SOFTWARE_EN    BIT(1)
#define DDRMON_CTRL_TIMER_CNT_EN   BIT(0)
#define DDRMON_CTRL_LP5_BANK_MASK  (BIT(8)|BIT(7))

#define DDRMON_CH_WR_NUM           0x20
#define DDRMON_CH_RD_NUM           0x24
#define DDRMON_CH_COUNT_NUM        0x28
#define DDRMON_CH_ACCESS_NUM       0x2c

#define RK3399_PMUGRF_OS_REG2      0x308
#define RK3568_PMUGRF_OS_REG2      0x208
#define RK3568_PMUGRF_OS_REG3      0x20c
#define RK3588_PMUGRF_OS_REG2      0x208
#define RK3588_PMUGRF_OS_REG3      0x20c
#define RK3588_PMUGRF_OS_REG4      0x210
#define RK3588_PMUGRF_OS_REG6      0x218

#define DDRTYPE_DDR3               3
#define DDRTYPE_LPDDR2             5
#define DDRTYPE_LPDDR3             6
#define DDRTYPE_LPDDR4             7
#define DDRTYPE_LPDDR4X            8
#define DDRTYPE_LPDDR5             9

typedef struct dfi_channel_count{
	uint32_t access;
	uint32_t cycles;
	uint32_t reads;
	uint32_t writes;
}dfi_channel_count;

typedef struct rockchip_dfi rockchip_dfi;
typedef int(*rockchip_dfi_init_fn)(rockchip_dfi*dfi);

struct rockchip_dfi{
	device*dev;
	uint8_t*regs;
	size_t regs_size;
	regmap*pmu;
	clk*clock;
	devfreq_event_device event;
	devfreq_event_desc desc;
	dfi_channel_count last[DFI_MAX_CHANNELS];
	uint32_t ddr_type;
	uint32_t lp5_bank_mode;
	unsigned channel_mask;
	unsigned max_channels;
	unsigned stride;
	bool ctrl_single;
	bool clock_enabled;
	bool counters_enabled;
};

static unsigned field_get(uint32_t value,uint32_t mask){
	return (value&mask)/(mask&(~mask+1U));
}

static uint32_t wm16(uint32_t mask,uint32_t value){
	unsigned shift=(unsigned)__builtin_ctz(mask);
	return (mask<<16)|((value<<shift)&mask);
}

static int rockchip_dfi_ctrl(rockchip_dfi*dfi,uint32_t*ctrl){
	uint32_t value=wm16(DDRMON_CTRL_LPDDR23,0)|
		wm16(DDRMON_CTRL_DDR4,0)|wm16(DDRMON_CTRL_LPDDR4,0)|
		wm16(DDRMON_CTRL_LPDDR5,0);
	switch(dfi->ddr_type){
		case DDRTYPE_DDR3:
			break;
		case DDRTYPE_LPDDR2:
		case DDRTYPE_LPDDR3:
			value|=wm16(DDRMON_CTRL_LPDDR23,1);
			break;
		case DDRTYPE_LPDDR4:
		case DDRTYPE_LPDDR4X:
			value|=wm16(DDRMON_CTRL_LPDDR4,1);
			break;
		case DDRTYPE_LPDDR5:
			if(mmio_read32(dfi->regs+DDRMON_VERSION)>=0x40)RET(ENOTSUP);
			value|=wm16(DDRMON_CTRL_LPDDR5,1)|
				wm16(DDRMON_CTRL_LP5_BANK_MASK,dfi->lp5_bank_mode);
			break;
		default:RET(ENOTSUP);
	}
	*ctrl=value;
	return 0;
}

static void rockchip_dfi_read(
	rockchip_dfi*dfi,dfi_channel_count count[DFI_MAX_CHANNELS]
){
	for(unsigned i=0;i<dfi->max_channels;i++){
		uint8_t*base;
		if(!(dfi->channel_mask&BIT(i)))continue;
		base=dfi->regs+i*dfi->stride;
		count[i].writes=mmio_read32(base+DDRMON_CH_WR_NUM);
		count[i].reads=mmio_read32(base+DDRMON_CH_RD_NUM);
		count[i].cycles=mmio_read32(base+DDRMON_CH_COUNT_NUM);
		count[i].access=mmio_read32(base+DDRMON_CH_ACCESS_NUM);
	}
}

static int rockchip_dfi_enable(devfreq_event_device*event){
	rockchip_dfi*dfi=devfreq_event_get_drvdata(event);
	uint32_t ctrl=0;
	int r;
	if(unlikely(!dfi||dfi->counters_enabled))RET(EINVAL);
	if(dfi->clock){
		if((r=clk_prepare_enable(dfi->clock))!=0)return r;
		dfi->clock_enabled=true;
	}
	if((r=rockchip_dfi_ctrl(dfi,&ctrl))!=0)goto fail;
	for(unsigned i=0;i<dfi->max_channels;i++){
		uint8_t*base;
		if(!(dfi->channel_mask&BIT(i)))continue;
		base=dfi->regs+i*dfi->stride;
		mmio_write32(
			base+DDRMON_CTRL,
			wm16(DDRMON_CTRL_TIMER_CNT_EN,0)|wm16(DDRMON_CTRL_SOFTWARE_EN,0)|wm16(DDRMON_CTRL_HARDWARE_EN,0)
		);
		mmio_write32(base+DDRMON_CTRL,ctrl);
		mmio_write32(base+DDRMON_CTRL,wm16(DDRMON_CTRL_SOFTWARE_EN,1));
		if(dfi->ctrl_single)break;
	}
	memzero(dfi->last,sizeof(dfi->last));
	dfi->counters_enabled=true;
	return 0;
fail:
	if(dfi->clock_enabled){
		clk_disable_unprepare(dfi->clock);
		dfi->clock_enabled=false;
	}
	return r;
}

static int rockchip_dfi_disable(devfreq_event_device*event){
	rockchip_dfi*dfi=devfreq_event_get_drvdata(event);
	if(unlikely(!dfi||!dfi->counters_enabled))RET(EINVAL);
	for(unsigned i=0;i<dfi->max_channels;i++){
		if(!(dfi->channel_mask&BIT(i)))continue;
		mmio_write32(dfi->regs+i*dfi->stride+DDRMON_CTRL,wm16(DDRMON_CTRL_SOFTWARE_EN,0));
		if(dfi->ctrl_single)break;
	}
	if(dfi->clock_enabled){
		clk_disable_unprepare(dfi->clock);
		dfi->clock_enabled=false;
	}
	dfi->counters_enabled=false;
	return 0;
}

static int rockchip_dfi_set(devfreq_event_device*event){
	rockchip_dfi*dfi=devfreq_event_get_drvdata(event);
	if(unlikely(!dfi||!dfi->counters_enabled))RET(EINVAL);
	rockchip_dfi_read(dfi,dfi->last);
	return 0;
}

static int rockchip_dfi_get(
	devfreq_event_device*event,devfreq_event_data*data
){
	rockchip_dfi*dfi=devfreq_event_get_drvdata(event);
	dfi_channel_count now[DFI_MAX_CHANNELS]={0};
	uint32_t busiest=0,cycles=0;
	if(unlikely(!dfi||!data||!dfi->counters_enabled))RET(EINVAL);
	rockchip_dfi_read(dfi,now);
	for(unsigned i=0;i<dfi->max_channels;i++){
		uint32_t access,elapsed;
		if(!(dfi->channel_mask&BIT(i)))continue;
		access=now[i].access-dfi->last[i].access;
		elapsed=now[i].cycles-dfi->last[i].cycles;
		if(access>busiest)busiest=access,cycles=elapsed;
	}
	memcpy(dfi->last,now,sizeof(now));
	data->load_count=(uint64_t)busiest*4U;
	data->total_count=cycles;
	return 0;
}

static int rockchip_dfi_reset(devfreq_event_device*event){
	return rockchip_dfi_set(event);
}

static const devfreq_event_ops rockchip_dfi_ops={
	.enable=rockchip_dfi_enable,
	.disable=rockchip_dfi_disable,
	.reset=rockchip_dfi_reset,
	.set_event=rockchip_dfi_set,
	.get_event=rockchip_dfi_get,
};

static int rk3399_dfi_init(rockchip_dfi*dfi){
	uint32_t value;
	int r;
	dfi->clock=clk_get(dfi->dev,"pclk_ddr_mon");
	if(!dfi->clock)return errno?:ENODEV;
	if((r=regmap_read(dfi->pmu,RK3399_PMUGRF_OS_REG2,&value))!=0)return r;
	dfi->ddr_type=field_get(value,0xe000U);
	dfi->channel_mask=BIT(0)|BIT(1),dfi->max_channels=2;
	dfi->stride=0x14,dfi->ctrl_single=true;
	return 0;
}

static int rk3568_dfi_init(rockchip_dfi*dfi){
	uint32_t reg2,reg3;
	int r;
	if((r=regmap_read(dfi->pmu,RK3568_PMUGRF_OS_REG2,&reg2))!=0)return r;
	if((r=regmap_read(dfi->pmu,RK3568_PMUGRF_OS_REG3,&reg3))!=0)return r;
	dfi->ddr_type=field_get(reg2,0xe000U);
	if(field_get(reg3,0xf0000000U)>=3)
		dfi->ddr_type|=field_get(reg3,0x3000U)<<3;
	dfi->channel_mask=BIT(0),dfi->max_channels=1;
	dfi->stride=0,dfi->ctrl_single=true;
	return 0;
}

static int rk3588_dfi_init(rockchip_dfi*dfi){
	uint32_t reg2,reg3,reg4,reg6;
	int r;
	if((r=regmap_read(dfi->pmu,RK3588_PMUGRF_OS_REG2,&reg2))!=0)return r;
	if((r=regmap_read(dfi->pmu,RK3588_PMUGRF_OS_REG3,&reg3))!=0)return r;
	if((r=regmap_read(dfi->pmu,RK3588_PMUGRF_OS_REG4,&reg4))!=0)return r;
	dfi->ddr_type=field_get(reg2,0xe000U);
	if(field_get(reg3,0xf0000000U)>=3)
		dfi->ddr_type|=field_get(reg3,0x3000U)<<3;
	dfi->channel_mask=field_get(reg2,0x30000000U)|
		(field_get(reg4,0x30000000U)<<2);
	dfi->max_channels=4,dfi->stride=0x4000;
	if(dfi->ddr_type==DDRTYPE_LPDDR5){
		if((r=regmap_read(dfi->pmu,RK3588_PMUGRF_OS_REG6,&reg6))!=0)return r;
		dfi->lp5_bank_mode=field_get(reg6,0x6U);
	}
	return dfi->channel_mask?0:ENODEV;
}

static int rockchip_dfi_probe(device*dev){
	rockchip_dfi*dfi;
	rockchip_dfi_init_fn init;
	size_t required;
	int r;
	if(unlikely(!dev||!(dfi=dev->data)||!dev->of.match||!dev->res))RET(EINVAL);
	init=(rockchip_dfi_init_fn)dev->of.match->data;
	if(unlikely(!init))RET(EINVAL);
	dfi->dev=dev;
	dfi->regs=(uint8_t*)(uintn_t)dev->res->base;
	dfi->regs_size=dev->res->length;
	dfi->pmu=syscon_regmap_lookup_by_phandle(dev,"rockchip,pmu");
	if(!dfi->pmu)return errno?:EPROBE_DEFER;
	if((r=init(dfi))!=0)goto fail;
	required=DDRMON_CH_ACCESS_NUM+sizeof(uint32_t);
	if(dfi->max_channels>1)required+=(dfi->max_channels-1)*dfi->stride;
	if(dfi->regs_size<required){
		r=ERANGE;
		goto fail;
	}
	dfi->desc.name=dev->id;
	dfi->desc.driver_data=dfi;
	dfi->desc.ops=&rockchip_dfi_ops;
	if((r=devfreq_event_register(&dfi->event,dev,&dfi->desc))!=0)goto fail;
	dev_info(dev,"DDR monitor registered: type %u, channels %#x",dfi->ddr_type,dfi->channel_mask);
	return 0;
fail:
	if(dfi->clock)clk_put(dfi->clock),dfi->clock=NULL;
	return r;
}

static int rockchip_dfi_remove(device*dev){
	rockchip_dfi*dfi;
	int r;
	if(unlikely(!dev||!(dfi=dev->data)))RET(EINVAL);
	if((r=devfreq_event_unregister(&dfi->event))!=0)return r;
	if(dfi->clock)clk_put(dfi->clock),dfi->clock=NULL;
	return 0;
}

static of_match rockchip_dfi_of_match[]={
	{"rockchip,rk3399-dfi",(void*)rk3399_dfi_init},
	{"rockchip,rk3568-dfi",(void*)rk3568_dfi_init},
	{"rockchip,rk3588-dfi",(void*)rk3588_dfi_init},
	{NULL,NULL},
};

static driver rockchip_dfi_driver={
	.id="rockchip-dfi",
	.name="Rockchip DDR monitor",
	.type=DRIVER_GENERIC,
	.probe=rockchip_dfi_probe,
	.remove=rockchip_dfi_remove,
	.data_size=sizeof(rockchip_dfi),
	.of=rockchip_dfi_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(rockchip_dfi_driver);

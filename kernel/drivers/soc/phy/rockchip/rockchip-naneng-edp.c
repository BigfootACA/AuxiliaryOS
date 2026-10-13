/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Rockchip RK3568 Naneng eDP transmitter PHY.
 */

#define TAG "rockchip-naneng-edp"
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
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>

#define EDP_PHY_CON0                 0x0000U
#define EDP_PHY_CON1                 0x0004U
#define EDP_PHY_CON2                 0x0008U
#define EDP_PHY_CON3                 0x000cU
#define EDP_PHY_CON4                 0x0010U
#define EDP_PHY_CON5                 0x0014U
#define EDP_PHY_CON6                 0x0018U
#define EDP_PHY_CON8                 0x0020U
#define EDP_PHY_CON9                 0x0024U
#define EDP_PHY_CON10                0x0028U
#define EDP_PHY_CON11                0x002cU
#define EDP_PHY_STATUS0              0x0030U
#define EDP_PHY_PLL_READY            BIT(0)
#define EDP_PHY_AUX_IDLE_STATUS      BIT(2)

typedef struct rk_edp_voltage{
	int amp;
	int scale;
	int emphasis;
}rk_edp_voltage;

typedef struct rk_edp_phy{
	device*dev;
	uint8_t*base;
	clk*pclk;
	clk*refclk;
	reset_control*apb_reset;
	phy lane;
	phy*phys[1];
	phy_provider provider;
	phy_configure_opts_dp config;
	bool powered;
	bool clocks_on;
}rk_edp_phy;

static const rk_edp_voltage rk_edp_voltages[4][4]={
	{{1,1,0},{2,1,4},{3,1,8},{4,1,13}},
	{{3,1,0},{5,1,7},{6,1,6},{-1,-1,-1}},
	{{5,1,0},{7,1,4},{-1,-1,-1},{-1,-1,-1}},
	{{7,1,0},{-1,-1,-1},{-1,-1,-1},{-1,-1,-1}},
};

static uint32_t rk_edp_field(unsigned high,unsigned low,uint32_t value){
	uint32_t width=high-low+1U;
	uint32_t mask=(uint32_t)BITMASK(width)<<low;
	return mask<<16|(value<<low&mask);
}

static inline uint32_t rk_edp_read(rk_edp_phy*edp,unsigned reg){
	return mmio_read32(edp->base+reg);
}

static inline void rk_edp_write(rk_edp_phy*edp,unsigned reg,uint32_t value){
	mmio_write32(edp->base+reg,value);
}

static int rk_edp_verify(const phy_configure_opts_dp*dp){
	if(unlikely(!dp||(dp->lanes!=1U&&dp->lanes!=2U&&dp->lanes!=4U)))return EINVAL;
	if(dp->set_rate&&dp->link_rate!=1620U&&dp->link_rate!=2700U)
		return ENOTSUP;
	if(dp->set_voltages)for(unsigned lane=0;lane<dp->lanes;lane++){
		if(
			dp->voltage[lane]>3U||dp->pre[lane]>3U||
			dp->voltage[lane]+dp->pre[lane]>3U||rk_edp_voltages[dp->voltage[lane]][dp->pre[lane]].amp<0
		)
			return EINVAL;
	}
	return 0;
}

static int rk_edp_set_voltages(rk_edp_phy*edp){
	for(unsigned lane=0;lane<edp->config.lanes;lane++){
		const rk_edp_voltage*value=&rk_edp_voltages
			[edp->config.voltage[lane]][edp->config.pre[lane]];
		rk_edp_write(edp,EDP_PHY_CON4,rk_edp_field(lane*4U+2U,lane*4U,(uint32_t)value->amp));
		rk_edp_write(edp,EDP_PHY_CON5,rk_edp_field(lane*2U+1U,lane*2U,(uint32_t)value->scale));
		rk_edp_write(edp,EDP_PHY_CON3,rk_edp_field(lane*4U+3U,lane*4U,(uint32_t)value->emphasis));
	}
	return 0;
}

static int rk_edp_set_rate(rk_edp_phy*edp){
	uint32_t inactive=(~(uint32_t)BITMASK(edp->config.lanes))&0xfU;
	rk_edp_write(edp,EDP_PHY_CON0,rk_edp_field(11,8,0xf)|rk_edp_field(7,4,0xf));
	usleep(100);
	rk_edp_write(edp,EDP_PHY_CON5,rk_edp_field(9,8,3));
	rk_edp_write(edp,EDP_PHY_CON0,rk_edp_field(0,0,1));
	if(edp->config.link_rate==1620U){
		rk_edp_write(edp,EDP_PHY_CON1,rk_edp_field(14,0,0x4380));
		rk_edp_write(edp,EDP_PHY_CON2,rk_edp_field(10,8,1)|rk_edp_field(5,4,1)|rk_edp_field(3,0,0));
	}else{
		rk_edp_write(edp,EDP_PHY_CON1,rk_edp_field(14,0,0x3840));
		rk_edp_write(edp,EDP_PHY_CON2,rk_edp_field(10,8,1)|rk_edp_field(5,4,0)|rk_edp_field(3,0,0));
	}
	rk_edp_write(edp,EDP_PHY_CON8,rk_edp_field(15,0,0x0800));
	rk_edp_write(edp,EDP_PHY_CON9,rk_edp_field(15,0,0));
	if(edp->config.ssc)
		rk_edp_write(edp,EDP_PHY_CON6,rk_edp_field(15,12,9)|
			rk_edp_field(11,11,1)|rk_edp_field(9,0,0x17d));
	else rk_edp_write(edp,EDP_PHY_CON6,rk_edp_field(11,11,0));
	rk_edp_write(edp,EDP_PHY_CON0,rk_edp_field(0,0,0));
	rk_edp_write(edp,EDP_PHY_CON0,rk_edp_field(7,4,inactive));
	for(unsigned timeout=10U;timeout;timeout--){
		if(rk_edp_read(edp,EDP_PHY_STATUS0)&EDP_PHY_PLL_READY)break;
		if(timeout==1U)return ETIMEDOUT;
		usleep(100);
	}
	rk_edp_write(edp,EDP_PHY_CON5,rk_edp_field(9,8,0));
	rk_edp_write(edp,EDP_PHY_CON0,rk_edp_field(11,8,inactive));
	return 0;
}

static int rk_edp_apply(rk_edp_phy*edp,bool set_rate,bool set_voltages){
	int r;
	if(set_rate&&(r=rk_edp_set_rate(edp))!=0)return r;
	if(set_voltages&&(r=rk_edp_set_voltages(edp))!=0)return r;
	return 0;
}

static int rk_edp_set_mode(phy*lane,phy_mode mode,unsigned submode){
	(void)submode;
	if(unlikely(!lane||!lane->private))return EINVAL;
	return mode==PHY_MODE_DP?0:EINVAL;
}

static int rk_edp_configure(phy*lane,const void*options){
	rk_edp_phy*edp=lane?lane->private:NULL;
	const phy_configure_opts_dp*dp=options;
	int r;
	if(unlikely(!edp||!dp))return EINVAL;
	if((r=rk_edp_verify(dp))!=0)return r;
	if(dp->set_rate){
		edp->config.link_rate=dp->link_rate;
		edp->config.ssc=dp->ssc;
	}
	if(dp->set_lanes)edp->config.lanes=dp->lanes;
	if(dp->set_voltages)for(unsigned i=0;i<dp->lanes;i++)
		edp->config.voltage[i]=dp->voltage[i],
		edp->config.pre[i]=dp->pre[i];
	if(!edp->powered)return 0;
	return rk_edp_apply(edp,dp->set_rate||dp->set_lanes,dp->set_voltages);
}

static void rk_edp_power_down_hw(rk_edp_phy*edp){
	rk_edp_write(edp,EDP_PHY_CON0,rk_edp_field(11,8,0xf)|rk_edp_field(7,4,0xf));
	usleep(100);
	rk_edp_write(edp,EDP_PHY_CON5,rk_edp_field(9,8,3));
	rk_edp_write(edp,EDP_PHY_CON0,rk_edp_field(0,0,1));
	rk_edp_write(edp,EDP_PHY_CON10,rk_edp_field(1,1,1)|rk_edp_field(0,0,1)|rk_edp_field(2,2,1));
}

static int rk_edp_power_on(phy*lane){
	rk_edp_phy*edp=lane?lane->private:NULL;
	int r;
	if(unlikely(!edp))return EINVAL;
	if(edp->powered)return 0;
	if((r=clk_prepare_enable(edp->pclk))!=0)return r;
	if((r=clk_prepare_enable(edp->refclk))!=0){
		clk_disable_unprepare(edp->pclk);return r;
	}
	edp->clocks_on=true;
	if(!(rk_edp_read(edp,EDP_PHY_CON10)&EDP_PHY_AUX_IDLE_STATUS)){
		edp->powered=true;
		if((r=rk_edp_apply(edp,true,true))!=0)goto fail_power;
		return 0;
	}
	(void)reset_control_assert(edp->apb_reset);
	usleep(100);
	if((r=reset_control_deassert(edp->apb_reset))!=0)goto fail;
	usleep(100);
	rk_edp_write(edp,EDP_PHY_CON10,rk_edp_field(1,1,1)|
		rk_edp_field(0,0,1)|rk_edp_field(2,2,1));
	rk_edp_write(edp,EDP_PHY_CON0,rk_edp_field(11,8,0xf)|
		rk_edp_field(7,4,0xf)|rk_edp_field(0,0,1));
	usleep(100);
	rk_edp_write(edp,EDP_PHY_CON11,rk_edp_field(14,12,4)|
		rk_edp_field(11,10,1)|rk_edp_field(9,8,1)|
		rk_edp_field(6,4,3)|rk_edp_field(2,0,1));
	rk_edp_write(edp,EDP_PHY_CON10,rk_edp_field(1,1,0)|rk_edp_field(0,0,0));
	usleep(100);
	rk_edp_write(edp,EDP_PHY_CON10,rk_edp_field(2,2,0));
	usleep(10000);
	edp->powered=true;
	if((r=rk_edp_apply(edp,true,true))!=0)goto fail_power;
	return 0;
fail_power:
	rk_edp_power_down_hw(edp);
	edp->powered=false;
fail:
	(void)reset_control_assert(edp->apb_reset);
	clk_disable_unprepare(edp->refclk);
	clk_disable_unprepare(edp->pclk);
	edp->clocks_on=false;
	return r;
}

static void rk_edp_power_off(phy*lane){
	rk_edp_phy*edp=lane?lane->private:NULL;
	if(!edp||!edp->powered)return;
	rk_edp_power_down_hw(edp);
	edp->powered=false;
	if(edp->clocks_on){
		clk_disable_unprepare(edp->refclk);
		clk_disable_unprepare(edp->pclk);
		edp->clocks_on=false;
	}
}

static const phy_ops rk_edp_ops={
	.power_on=rk_edp_power_on,
	.power_off=rk_edp_power_off,
	.set_mode=rk_edp_set_mode,
	.configure=rk_edp_configure,
};

static void rk_edp_put_resources(rk_edp_phy*edp){
	if(!edp)return;
	rk_edp_power_off(&edp->lane);
	if(edp->apb_reset)(void)reset_control_assert(edp->apb_reset);
	reset_control_put(edp->apb_reset),edp->apb_reset=NULL;
	clk_put(edp->refclk),edp->refclk=NULL;
	clk_put(edp->pclk),edp->pclk=NULL;
}

static int rk_edp_probe(device*dev){
	rk_edp_phy*edp;
	uint32_t cells;
	int r;
	if(unlikely(!dev||!(edp=dev->data)||!dev->res||dev->res->length<0x38U))
		return ENODEV;
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells!=0U)return EINVAL;
	edp->dev=dev,edp->base=(uint8_t*)(uintptr_t)dev->res->base;
	edp->refclk=clk_get(dev,"refclk"),edp->pclk=clk_get(dev,"pclk");
	if(!edp->refclk||!edp->pclk){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	edp->apb_reset=reset_control_get(dev,"apb");
	if(!edp->apb_reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	edp->config=(phy_configure_opts_dp){
		.link_rate=1620,
		.lanes=4,
		.ssc=true,
	};
	edp->lane=(phy){.dev=dev,.ops=&rk_edp_ops,.private=edp};
	edp->phys[0]=&edp->lane;
	edp->provider=(phy_provider){
		.dev=dev,
		.phys=edp->phys,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&edp->provider))!=0)goto fail;
	dev_info(dev,"RK3568 Naneng eDP PHY registered");
	return 0;
fail:
	rk_edp_put_resources(edp);
	return r;
}

static int rk_edp_remove(device*dev){
	rk_edp_phy*edp=dev?dev->data:NULL;
	int r;
	if(unlikely(!edp))return EINVAL;
	if(edp->provider.registered&&(r=phy_provider_unregister(&edp->provider))!=0)return r;
	rk_edp_put_resources(edp);
	return 0;
}

static const of_match rk_edp_of_match[]={
	{"rockchip,rk3568-edp-phy",NULL},
	{NULL,NULL},
};

static driver rk_edp_driver={
	.id="rockchip-naneng-edp-phy",
	.name="Rockchip Naneng eDP PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rk_edp_phy),
	.probe=rk_edp_probe,
	.remove=rk_edp_remove,
	.of=(of_match*)rk_edp_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(rk_edp_driver);

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner H3 HDMI PHY, adapted from Linux sun8i_hdmi_phy.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/drm.h>
#include<kernel/phy.h>
#include<kernel/reset.h>
#include<kernel/driver/clock.h>
#include<platform.h>

#define PHY_READ_EN     0x010
#define PHY_UNSCRAMBLE  0x014
#define PHY_ANA_CFG1    0x020
#define PHY_ANA_CFG2    0x024
#define PHY_ANA_CFG3    0x028
#define PHY_PLL_CFG1    0x02c
#define PHY_PLL_CFG2    0x030
#define PHY_PLL_CFG3    0x034
#define PHY_READ_MAGIC  0x54524545U
#define PHY_SCRAMBLE_MAGIC 0x42494e47U
#define PHY_CFG1_ENBI   BIT(0)
#define PHY_CFG1_ENVBS  BIT(1)
#define PHY_CFG1_LDOEN  BIT(2)
#define PHY_CFG1_CKEN   BIT(3)
#define PHY_CFG1_TXEN   (0xfU<<12)
#define PHY_CFG1_TMDSCLK BIT(16)
#define PHY_PLL_ENABLE  BIT(31)

typedef struct sun8i_hdmi_phy{
	device*dev;
	uint8_t*base;
	clk*bus,*mod,*pll;
	reset_control*reset;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	uint64_t pixel_clock;
}sun8i_hdmi_phy;

static inline void phy_write(sun8i_hdmi_phy*p,unsigned reg,uint32_t value){
	mmio_write32(p->base+reg,value);
}

static int sun8i_phy_init(phy*lane){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	if(unlikely(!p))RET(EINVAL);
	CHKRET(reset_control_deassert(p->reset));
	CHKRET(clk_prepare_enable(p->bus));
	CHKRET(clk_prepare_enable(p->mod));
	phy_write(p,PHY_READ_EN,PHY_READ_MAGIC);
	phy_write(p,PHY_UNSCRAMBLE,PHY_SCRAMBLE_MAGIC);
	phy_write(p,PHY_ANA_CFG1,PHY_CFG1_ENBI);
	for(unsigned i=0;i<128;i++)cpu_relax();
	phy_write(p,PHY_ANA_CFG1,PHY_CFG1_ENBI|PHY_CFG1_TMDSCLK);
	return 0;
}

static void sun8i_phy_exit(phy*lane){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	if(!p)return;
	clk_disable_unprepare(p->mod),clk_disable_unprepare(p->bus);
}

static int sun8i_phy_power_on(phy*lane){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	if(unlikely(!p))RET(EINVAL);
	phy_write(p,PHY_ANA_CFG1,PHY_CFG1_ENBI|PHY_CFG1_ENVBS|PHY_CFG1_LDOEN|
		PHY_CFG1_CKEN|PHY_CFG1_TMDSCLK|PHY_CFG1_TXEN);
	return 0;
}

static void sun8i_phy_power_off(phy*lane){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	if(!p)return;
	phy_write(p,PHY_ANA_CFG1,PHY_CFG1_ENBI|PHY_CFG1_ENVBS|PHY_CFG1_LDOEN);
	phy_write(p,PHY_PLL_CFG1,0);
}

static int sun8i_phy_mode(phy*lane,phy_mode mode,unsigned submode){
	(void)lane;(void)submode;
	return mode==PHY_MODE_HDMI?0:ENOTSUP;
}

static int sun8i_phy_configure(phy*lane,const void*options){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	const drm_phy_configure_opts_hdmi*opts=options;
	uint32_t cfg2,cfg3;
	if(unlikely(!p||!opts||opts->pixel_clock<25000000||
	   opts->pixel_clock>165000000))RET(ERANGE);
	p->pixel_clock=opts->pixel_clock;
	(void)clk_set_rate(p->mod,opts->pixel_clock);
	if(opts->pixel_clock<=27000000)cfg2=0x39dc5040U,cfg3=0x80084343U;
	else if(opts->pixel_clock<=74250000)cfg2=0x39dc5040U,cfg3=0x80084381U;
	else cfg2=0x39dc78c0U,cfg3=0x800843c1U;
	phy_write(p,PHY_ANA_CFG1,0);
	phy_write(p,PHY_PLL_CFG2,cfg2);
	phy_write(p,PHY_PLL_CFG3,1);
	phy_write(p,PHY_PLL_CFG1,PHY_PLL_ENABLE|0x01dc0000U);
	phy_write(p,PHY_ANA_CFG2,cfg2);
	phy_write(p,PHY_ANA_CFG3,cfg3);
	return 0;
}

static const phy_ops sun8i_hdmi_phy_ops={
	.init=sun8i_phy_init,.exit=sun8i_phy_exit,.power_on=sun8i_phy_power_on,
	.power_off=sun8i_phy_power_off,.set_mode=sun8i_phy_mode,
	.configure=sun8i_phy_configure,
};

static int sun8i_hdmi_phy_probe(device*dev){
	sun8i_hdmi_phy*p;
	if(unlikely(!dev||!(p=dev->data)||!dev->res||dev->res->length<0x100))
		RET(ENODEV);
	p->dev=dev,p->base=(uint8_t*)(uintptr_t)dev->res->base;
	p->bus=clk_get(dev,"bus"),p->mod=clk_get(dev,"mod");
	p->pll=clk_get(dev,"pll-0");
	if(!p->bus||!p->mod||!p->pll)RET(errno?:EPROBE_DEFER);
	p->reset=reset_control_get(dev,"phy");
	if(!p->reset)RET(errno?:EPROBE_DEFER);
	p->lane=(phy){.dev=dev,.ops=&sun8i_hdmi_phy_ops,.private=p};
	p->lanes[0]=&p->lane;
	p->provider=(phy_provider){.dev=dev,.phys=p->lanes,.count=1,.cells=0};
	CHKRET(phy_provider_register(&p->provider));
	dev_info(dev,"H3 HDMI PHY provider");
	return 0;
}

static const of_match sun8i_hdmi_phy_of_match[]={
	{"allwinner,sun8i-h3-hdmi-phy",NULL},
	{"allwinner,sun8i-a83t-hdmi-phy",NULL},
	{"allwinner,sun50i-a64-hdmi-phy",NULL},
	{NULL,NULL},
};

static driver sun8i_hdmi_phy_driver={
	.id="sun8i-hdmi-phy",.name="Allwinner HDMI PHY",
	.type=DRIVER_GENERIC,.data_size=sizeof(sun8i_hdmi_phy),
	.probe=sun8i_hdmi_phy_probe,.of=(of_match*)sun8i_hdmi_phy_of_match,
	.features={.mmio=true,.translatable=true},
};

REGISTER_DRIVER(sun8i_hdmi_phy_driver);

/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Allwinner HDMI PHY variants, adapted from Linux sun8i_hdmi_phy.c.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/clock.h>
#include<platform.h>
#include"sun8i-hdmi-internal.h"

#define PHY_DBG_CTRL        0x0000
#define PHY_REXT_CTRL       0x0004
#define PHY_READ_EN         0x0010
#define PHY_UNSCRAMBLE      0x0014
#define PHY_ANA_CFG1        0x0020
#define PHY_ANA_CFG2        0x0024
#define PHY_ANA_CFG3        0x0028
#define PHY_PLL_CFG1        0x002c
#define PHY_PLL_CFG2        0x0030
#define PHY_PLL_CFG3        0x0034
#define PHY_ANA_STS         0x0038
#define PHY_CEC             0x003c

#define DBG_PX_LOCK         BIT(0)
#define DBG_POL_MASK        (BIT(8)|BIT(9))
#define DBG_POL_NHSYNC      BIT(8)
#define DBG_POL_NVSYNC      BIT(9)
#define DBG_ADDR_MASK       (0xffU<<16)
#define DBG_ADDR(v)         ((uint32_t)(v)<<16)
#define REXT_ENABLE         BIT(31)
#define PHY_READ_MAGIC      0x54524545U
#define PHY_SCRAMBLE_MAGIC  0x42494e47U

#define ANA1_CALSW          BIT(28)
#define ANA1_SVBH(v)        ((uint32_t)(v)<<24)
#define ANA1_AMP_OPT        BIT(23)
#define ANA1_EMP_OPT        BIT(22)
#define ANA1_AMPCK_OPT      BIT(21)
#define ANA1_EMPCK_OPT      BIT(20)
#define ANA1_ENRCAL         BIT(19)
#define ANA1_ENCALOG        BIT(18)
#define ANA1_SCKTMDS        BIT(17)
#define ANA1_TMDSCLK        BIT(16)
#define ANA1_TXEN           (0xfU<<12)
#define ANA1_BIAS           (0xfU<<8)
#define ANA1_ENP2S_CLK      BIT(7)
#define ANA1_ENP2S_DATA     (0x7U<<4)
#define ANA1_CKEN           BIT(3)
#define ANA1_LDOEN          BIT(2)
#define ANA1_ENVBS          BIT(1)
#define ANA1_ENBI           BIT(0)

#define ANA2_M_EN           BIT(31)
#define ANA2_DENCK          BIT(22)
#define ANA2_DEN            BIT(21)
#define ANA2_CKSS(v)        ((uint32_t)(v)<<17)
#define ANA2_BIGSWCK        BIT(16)
#define ANA2_BIGSW          BIT(15)
#define ANA2_CSMPS(v)       ((uint32_t)(v)<<13)
#define ANA2_SLV(v)         ((uint32_t)(v)<<10)
#define ANA2_RESDI(v)       ((uint32_t)(v)&0x3fU)

#define ANA3_WIRE(v)        ((uint32_t)(v)<<18)
#define ANA3_AMPCK(v)       ((uint32_t)(v)<<14)
#define ANA3_AMP(v)         ((uint32_t)(v)<<7)
#define ANA3_EMP(v)         ((uint32_t)(v)<<4)
#define ANA3_SDAEN          BIT(2)
#define ANA3_SCLEN          BIT(0)

#define PLL1_OD1            BIT(31)
#define PLL1_OD             BIT(30)
#define PLL1_LDO2           BIT(29)
#define PLL1_LDO1           BIT(28)
#define PLL1_HV33           BIT(27)
#define PLL1_CKIN_SEL       BIT(26)
#define PLL1_ENABLE         BIT(25)
#define PLL1_LDO_VSET(v)    ((uint32_t)(v)<<22)
#define PLL1_UNKNOWN(v)     ((uint32_t)(v)<<20)
#define PLL1_PLLDBEN        BIT(19)
#define PLL1_CS             BIT(18)
#define PLL1_CP_S(v)        ((uint32_t)(v)<<13)
#define PLL1_CNT_INT(v)     ((uint32_t)(v)<<7)
#define PLL1_BWS            BIT(6)
#define PLL1_B_IN_MASK      0x3fU

#define PLL2_SV_H           BIT(31)
#define PLL2_VCOGAIN_EN     BIT(19)
#define PLL2_VCO_S(v)       ((uint32_t)(v)<<12)
#define PLL2_SDIV2          BIT(9)
#define PLL2_S(v)           ((uint32_t)(v)<<6)
#define PLL2_PREDIV_MASK    0xfU
#define PLL3_SOUT_DIV2      BIT(0)
#define ANA_STS_B_SHIFT     11
#define ANA_STS_B_MASK      (0x3fU<<ANA_STS_B_SHIFT)
#define ANA_STS_RCAL_DONE   BIT(7)
#define ANA_STS_RCAL_MASK   0x3fU

#define DW_PHY_I2C_ADDR     0x69

static const sun8i_phy_mpll h6_mpll[]={
	{30666000,0x00b3,0x0000},{36800000,0x00b3,0x0000},
	{46000000,0x00b3,0x0000},{61333000,0x0072,0x0001},
	{73600000,0x0072,0x0001},{92000000,0x0072,0x0001},
	{122666000,0x0051,0x0002},{147200000,0x0051,0x0002},
	{184000000,0x0051,0x0002},{226666000,0x0040,0x0003},
	{272000000,0x0040,0x0003},{340000000,0x0040,0x0003},
	{594000000,0x1a40,0x0003},
};

static const sun8i_phy_mpll h616_mpll[]={
	{27000000,0x00b3,0x0003},{74250000,0x0072,0x0003},
	{148500000,0x0051,0x0003},{297000000,0x0040,0x0003},
	{594000000,0x1a40,0x0003},
};

static const sun8i_phy_current h6_current[]={
	{27000000,0x0012},{74250000,0x0013},{148500000,0x0019},
	{297000000,0x0019},{594000000,0x0010},
};

static const sun8i_phy_current h616_current[]={
	{27000000,0x0012},{74250000,0x0013},{148500000,0x0019},
	{297000000,0x0019},{594000000,0x0010},
};

static const sun8i_phy_config h6_config[]={
	{27000000,0x8009,0x0007,0x02b0},
	{74250000,0x8009,0x0006,0x022d},
	{148500000,0x8029,0x0006,0x0270},
	{297000000,0x8039,0x0005,0x01ab},
	{594000000,0x8029,0x0000,0x008a},
};

static const sun8i_phy_config h616_config[]={
	{27000000,0x8009,0x0007,0x02b0},
	{74250000,0x8019,0x0004,0x0290},
	{148500000,0x8019,0x0004,0x0290},
	{297000000,0x8039,0x0004,0x022b},
	{594000000,0x8029,0x0000,0x008a},
};

static inline uint32_t phy_read(sun8i_hdmi_phy*p,unsigned reg){
	return mmio_read32(p->base+reg);
}

void sun8i_phy_write(sun8i_hdmi_phy*p,unsigned reg,uint32_t value){
	mmio_write32(p->base+reg,value);
}

void sun8i_phy_update(sun8i_hdmi_phy*p,unsigned reg,uint32_t mask,uint32_t value){
	sun8i_phy_write(p,reg,(phy_read(p,reg)&~mask)|(value&mask));
}

#define phy_write sun8i_phy_write
#define phy_update sun8i_phy_update

static void sun8i_phy_set_polarity(sun8i_hdmi_phy*p,uint32_t flags){
	uint32_t value=0;
	if(flags&DISPLAY_TIMING_NHSYNC)value|=DBG_POL_NHSYNC;
	if(flags&DISPLAY_TIMING_NVSYNC)value|=DBG_POL_NVSYNC;
	phy_update(p,PHY_DBG_CTRL,DBG_POL_MASK,value);
}

static void sun8i_phy_unlock(sun8i_hdmi_phy*p){
	phy_write(p,PHY_READ_EN,PHY_READ_MAGIC);
	phy_write(p,PHY_UNSCRAMBLE,PHY_SCRAMBLE_MAGIC);
}

static void sun8i_phy_init_a83t(sun8i_hdmi_phy*p){
	sun8i_phy_unlock(p);
	phy_update(p,PHY_DBG_CTRL,DBG_PX_LOCK,DBG_PX_LOCK);
	phy_update(p,PHY_DBG_CTRL,DBG_ADDR_MASK,DBG_ADDR(DW_PHY_I2C_ADDR));
}

static void sun8i_phy_init_h6(sun8i_hdmi_phy*p){
	phy_update(p,PHY_REXT_CTRL,REXT_ENABLE,REXT_ENABLE);
	phy_update(p,PHY_REXT_CTRL,0xffff0000U,0x80c00000U);
}

static void sun8i_phy_init_h3(sun8i_hdmi_phy*p){
	uint32_t value;
	sun8i_phy_unlock(p);
	phy_write(p,PHY_ANA_CFG1,0);
	phy_update(p,PHY_ANA_CFG1,ANA1_ENBI,ANA1_ENBI),usleep(5);
	phy_update(p,PHY_ANA_CFG1,ANA1_TMDSCLK,ANA1_TMDSCLK);
	phy_update(p,PHY_ANA_CFG1,ANA1_ENVBS,ANA1_ENVBS),usleep(10);
	phy_update(p,PHY_ANA_CFG1,ANA1_LDOEN,ANA1_LDOEN),usleep(5);
	phy_update(p,PHY_ANA_CFG1,ANA1_CKEN,ANA1_CKEN),usleep(40);
	phy_update(p,PHY_ANA_CFG1,ANA1_ENRCAL,ANA1_ENRCAL),usleep(100);
	phy_update(p,PHY_ANA_CFG1,ANA1_ENCALOG,ANA1_ENCALOG);
	phy_update(p,PHY_ANA_CFG1,ANA1_ENP2S_DATA,ANA1_ENP2S_DATA);
	for(unsigned timeout=20;timeout;timeout--){
		if(phy_read(p,PHY_ANA_STS)&ANA_STS_RCAL_DONE)break;
		usleep(100);
	}
	phy_update(p,PHY_ANA_CFG1,ANA1_ENP2S_CLK,ANA1_ENP2S_CLK);
	phy_update(p,PHY_ANA_CFG1,ANA1_BIAS,ANA1_BIAS);
	phy_update(p,PHY_ANA_CFG3,ANA3_SCLEN|ANA3_SDAEN,ANA3_SCLEN|ANA3_SDAEN);
	phy_update(p,PHY_PLL_CFG1,PLL1_CKIN_SEL,0);
	phy_write(p,PHY_CEC,0);
	value=phy_read(p,PHY_ANA_STS);
	p->rcal=(value&ANA_STS_RCAL_MASK)>>2;
}

int sun8i_phy_init(phy*lane){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	int r;
	if(unlikely(!p||!p->variant))RET(EINVAL);
	if((r=reset_control_deassert(p->reset))!=0)return r;
	if((r=clk_prepare_enable(p->bus))!=0)goto fail_reset;
	if((r=clk_prepare_enable(p->mod))!=0)goto fail_bus;
	if((r=sun8i_phy_clock_enable(p))!=0)goto fail_mod;
	p->clocks_on=true;
	switch(p->variant->kind){
		case SUN8I_PHY_A83T:sun8i_phy_init_a83t(p);break;
		case SUN8I_PHY_H3:sun8i_phy_init_h3(p);break;
		case SUN8I_PHY_H6:
		case SUN8I_PHY_H616:sun8i_phy_init_h6(p);break;
	}
	return 0;
fail_mod:
	clk_disable_unprepare(p->mod);
fail_bus:
	clk_disable_unprepare(p->bus);
fail_reset:
	reset_control_assert(p->reset);
	return r;
}

void sun8i_phy_exit(phy*lane){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	if(!p||!p->clocks_on)return;
	sun8i_phy_clock_disable(p);
	clk_disable_unprepare(p->mod);
	clk_disable_unprepare(p->bus);
	reset_control_assert(p->reset);
	p->clocks_on=false,p->controller=NULL,p->controller_ops=NULL;
}

static int sun8i_h3_configure(sun8i_hdmi_phy*p,uint64_t clock){
	uint32_t pll1=PLL1_LDO2|PLL1_LDO1|PLL1_LDO_VSET(7)|PLL1_UNKNOWN(1)|
		PLL1_PLLDBEN|PLL1_CS|PLL1_CP_S(2)|PLL1_CNT_INT(63)|PLL1_BWS;
	uint32_t pll2=PLL2_SV_H|PLL2_VCOGAIN_EN|PLL2_SDIV2;
	uint32_t ana1=ANA1_SVBH(1)|ANA1_AMP_OPT|ANA1_EMP_OPT|ANA1_AMPCK_OPT|
		ANA1_EMPCK_OPT|ANA1_ENRCAL|ANA1_ENCALOG|ANA1_SCKTMDS|
		ANA1_TMDSCLK|ANA1_TXEN|ANA1_BIAS|ANA1_ENP2S_DATA|ANA1_CKEN|
		ANA1_LDOEN|ANA1_ENVBS|ANA1_ENBI;
	uint32_t ana2=ANA2_M_EN|ANA2_DENCK|ANA2_DEN|ANA2_CKSS(1)|ANA2_CSMPS(1);
	uint32_t ana3=ANA3_WIRE(0x3e0)|ANA3_SDAEN|ANA3_SCLEN;
	uint32_t value,b_offset=0;
	int r;
	if((r=sun8i_phy_clock_set_rate(p,clock))!=0)return r;
	if(clock<=27000000){
		pll1|=PLL1_HV33|PLL1_CNT_INT(32);
		pll2|=PLL2_VCO_S(4)|PLL2_S(4),ana1|=ANA1_CALSW;
		ana2|=ANA2_SLV(4)|ANA2_RESDI(p->rcal);
		ana3|=ANA3_AMPCK(3)|ANA3_AMP(5);
	}else if(clock<=74250000){
		pll1|=PLL1_HV33|PLL1_CNT_INT(32);
		pll2|=PLL2_VCO_S(4)|PLL2_S(5),ana1|=ANA1_CALSW;
		ana2|=ANA2_SLV(4)|ANA2_RESDI(p->rcal);
		ana3|=ANA3_AMPCK(5)|ANA3_AMP(7);
	}else if(clock<=148500000){
		pll1|=PLL1_HV33|PLL1_CNT_INT(32);
		pll2|=PLL2_VCO_S(4)|PLL2_S(6);
		ana2|=ANA2_BIGSWCK|ANA2_BIGSW|ANA2_SLV(2);
		ana3|=ANA3_AMPCK(7)|ANA3_AMP(9);
	}else{
		b_offset=2,pll1|=PLL1_CNT_INT(63);
		pll2|=PLL2_VCO_S(6)|PLL2_S(7);
		ana2|=ANA2_BIGSWCK|ANA2_BIGSW|ANA2_SLV(4);
		ana3|=ANA3_AMPCK(9)|ANA3_AMP(13)|ANA3_EMP(3);
	}
	phy_update(p,PHY_ANA_CFG1,ANA1_TXEN,0);
	phy_write(p,PHY_PLL_CFG1,(phy_read(p,PHY_PLL_CFG1)&PLL1_CKIN_SEL)|
		(pll1&~PLL1_CKIN_SEL));
	phy_write(p,PHY_PLL_CFG2,(phy_read(p,PHY_PLL_CFG2)&PLL2_PREDIV_MASK)|
		(pll2&~PLL2_PREDIV_MASK));
	usleep(10000);
	phy_write(p,PHY_PLL_CFG3,PLL3_SOUT_DIV2);
	phy_update(p,PHY_PLL_CFG1,PLL1_ENABLE,PLL1_ENABLE);
	msleep(100);
	value=(phy_read(p,PHY_ANA_STS)&ANA_STS_B_MASK)>>ANA_STS_B_SHIFT;
	value=MIN(value+b_offset,0x3fU);
	phy_update(p,PHY_PLL_CFG1,PLL1_OD1|PLL1_OD,PLL1_OD1|PLL1_OD);
	phy_update(p,PHY_PLL_CFG1,PLL1_B_IN_MASK,value);
	msleep(100);
	phy_write(p,PHY_ANA_CFG1,ana1);
	phy_write(p,PHY_ANA_CFG2,ana2);
	phy_write(p,PHY_ANA_CFG3,ana3);
	return 0;
}

static int sun8i_a83t_configure(sun8i_hdmi_phy*p,uint64_t clock){
	const phy_hdmi_controller_ops*ops=p->controller_ops;
	int r;
	if(unlikely(!ops||!ops->i2c_set_addr||!ops->i2c_write||!ops->gen2_pddq||!ops->gen2_txpwron||!ops->gen2_reset))RET(ENOTSUP);
	phy_update(p,PHY_REXT_CTRL,REXT_ENABLE,REXT_ENABLE);
	ops->gen2_txpwron(p->controller,false),ops->gen2_pddq(p->controller,true);
	ops->gen2_reset(p->controller),ops->gen2_pddq(p->controller,false);
	CHKRET(ops->i2c_set_addr(p->controller,DW_PHY_I2C_ADDR));
#define PHY_I2C(_data,_addr) do{ \
	if((r=ops->i2c_write(p->controller,(_data),(_addr)))!=0)return r; \
}while(0)
	if(clock<=27000000){
		PHY_I2C(0x01e0,0x06);PHY_I2C(0x0000,0x15);
		PHY_I2C(0x08da,0x10);PHY_I2C(0x0007,0x19);
		PHY_I2C(0x0318,0x0e);PHY_I2C(0x8009,0x09);
	}else if(clock<=74250000){
		PHY_I2C(0x0540,0x06);PHY_I2C(0x0005,0x15);
		PHY_I2C(0x0000,0x10);PHY_I2C(0x0007,0x19);
		PHY_I2C(0x02b5,0x0e);PHY_I2C(0x8009,0x09);
	}else if(clock<=148500000){
		PHY_I2C(0x04a0,0x06);PHY_I2C(0x000a,0x15);
		PHY_I2C(0x0000,0x10);PHY_I2C(0x0002,0x19);
		PHY_I2C(0x0021,0x0e);PHY_I2C(0x8029,0x09);
	}else{
		PHY_I2C(0x0000,0x06);PHY_I2C(0x000f,0x15);
		PHY_I2C(0x0000,0x10);PHY_I2C(0x0002,0x19);
		PHY_I2C(0x0000,0x0e);PHY_I2C(0x802b,0x09);
	}
	PHY_I2C(0x0000,0x1e);PHY_I2C(0x0000,0x13);PHY_I2C(0x0000,0x17);
#undef PHY_I2C
	return 0;
}

static int sun8i_synopsys_configure(sun8i_hdmi_phy*p,uint64_t clock){
	const sun8i_phy_mpll*mpll;
	const sun8i_phy_current*current;
	const sun8i_phy_config*config;
	size_t mpll_count,current_count,config_count;
	const phy_hdmi_controller_ops*ops=p->controller_ops;
	int r;
	if(unlikely(!ops||!ops->i2c_set_addr||!ops->i2c_write||!ops->gen2_pddq||!ops->gen2_txpwron||!ops->gen2_reset))RET(ENOTSUP);
	if(p->variant->kind==SUN8I_PHY_H616){
		mpll=h616_mpll,mpll_count=ARRAYLEN(h616_mpll);
		current=h616_current,current_count=ARRAYLEN(h616_current);
		config=h616_config,config_count=ARRAYLEN(h616_config);
	}else{
		mpll=h6_mpll,mpll_count=ARRAYLEN(h6_mpll);
		current=h6_current,current_count=ARRAYLEN(h6_current);
		config=h6_config,config_count=ARRAYLEN(h6_config);
	}
	while(mpll_count&&clock>mpll->max_clock)mpll++,mpll_count--;
	while(current_count&&clock>current->max_clock)current++,current_count--;
	while(config_count&&clock>config->max_clock)config++,config_count--;
	if(!mpll_count||!current_count||!config_count)RET(ERANGE);
	ops->gen2_txpwron(p->controller,false),ops->gen2_pddq(p->controller,true);
	ops->gen2_reset(p->controller),ops->gen2_pddq(p->controller,false);
	CHKRET(ops->i2c_set_addr(p->controller,DW_PHY_I2C_ADDR));
#define PHY_I2C(_data,_addr) do{ \
	if((r=ops->i2c_write(p->controller,(_data),(_addr)))!=0)return r; \
}while(0)
	PHY_I2C(mpll->cpce,0x06);PHY_I2C(mpll->gmp,0x15);
	PHY_I2C(current->current,0x10);PHY_I2C(0,0x13);
	PHY_I2C(0x0001,0x17);PHY_I2C(config->termination,0x19);
	PHY_I2C(config->symbol,0x09);PHY_I2C(config->level,0x0e);
	PHY_I2C(0x8000,0x05);
#undef PHY_I2C
	return 0;
}

static bool sun8i_phy_controller_ready(const sun8i_hdmi_phy*p){
	const phy_hdmi_controller_ops*ops=p?p->controller_ops:NULL;
	return p&&p->controller&&ops&&ops->i2c_set_addr&&ops->i2c_write&&
		ops->gen2_pddq&&ops->gen2_txpwron&&ops->gen2_reset;
}

int sun8i_phy_configure(phy*lane,const void*options){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	const phy_configure_opts_hdmi*opts=options;
	if(unlikely(!p||!p->variant||!opts||opts->pixel_clock<25000000||opts->pixel_clock>p->variant->max_pixel_clock))RET(ERANGE);
	p->pixel_clock=opts->pixel_clock,p->controller=opts->controller;
	p->controller_ops=opts->controller_ops;
	if(p->variant->kind!=SUN8I_PHY_H3&&!sun8i_phy_controller_ready(p)){
		p->controller=NULL;
		p->controller_ops=NULL;
		RET(ENOTSUP);
	}
	sun8i_phy_set_polarity(p,opts->flags);
	switch(p->variant->kind){
		case SUN8I_PHY_A83T:return sun8i_a83t_configure(p,opts->pixel_clock);
		case SUN8I_PHY_H3:return sun8i_h3_configure(p,opts->pixel_clock);
		case SUN8I_PHY_H6:
		case SUN8I_PHY_H616:return sun8i_synopsys_configure(p,opts->pixel_clock);
	}
	RET(ENOTSUP);
}

int sun8i_phy_power_on(phy*lane){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	if(unlikely(!p||!p->variant))RET(EINVAL);
	if(p->variant->kind!=SUN8I_PHY_H3){
		if(unlikely(!sun8i_phy_controller_ready(p)))RET(ENOTSUP);
		p->controller_ops->gen2_pddq(p->controller,false);
		p->controller_ops->gen2_txpwron(p->controller,true);
	}
	return 0;
}

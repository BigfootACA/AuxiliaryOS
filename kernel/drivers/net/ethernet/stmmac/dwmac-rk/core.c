/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Rockchip DesignWare Ethernet glue, adapted from Linux dwmac-rk. */

#define TAG "dwmac-rk"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<linux/mii.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include<platform.h>
#include"../stmmac.h"
#include"dwmac-rk.h"

#define RK_GRF_MACPHY_CON0 0x0b00
#define RK_GRF_MACPHY_CON1 0x0b04
#define RK_GRF_MACPHY_CON2 0x0b08
#define RK_GRF_MACPHY_CON3 0x0b0c
#define RK_MACPHY_ENABLE       RK_BIT(0)
#define RK_MACPHY_DISABLE      RK_CLEAR(0)
#define RK_MACPHY_CFG_CLK_50M  RK_BIT(14)
#define RK_MACPHY_RMII_MODE    RK_FIELD(7,6,1)
#define RK_MACPHY_ID_HI        RK_FIELD(15,0,0x1234)
#define RK_MACPHY_ID_LO        RK_FIELD(5,0,0x35)

#define RK_FEPHY_SHUTDOWN          RK_BIT(1)
#define RK_FEPHY_POWERUP           RK_CLEAR(1)
#define RK_FEPHY_INTERNAL_RMII_SEL RK_BIT(6)
#define RK_FEPHY_24M_CLK_SEL       RK_FIELD(9,8,3)
#define RK_FEPHY_PHY_ID            RK_BIT(11)

#define RK_XPCS_APB_INCREMENT 4U
#define RK_XPCS_APB_MASK      0x1fffffU
#define RK_XPCS_SR_MII_BASE   0x1f0000U
#define RK_XPCS_SR_MII1_BASE  0x1a0000U
#define RK_XPCS_VR_DIG_CTRL1  0x8000U
#define RK_XPCS_VR_AN_CTRL    0x8001U
#define RK_XPCS_VR_AN_STATUS  0x8002U
#define RK_XPCS_VR_LINK_TIMER 0x800aU
#define RK_XPCS_MAC_AUTO_SW   0x0200U
#define RK_XPCS_SGMII_AN      ((2U<<1)|BIT(0))
#define RK_XPCS_QSGMII_AN     ((3U<<1)|BIT(0))
#define RK_XPCS_AN_ENABLE \
	(BMCR_ANENABLE|BMCR_ANRESTART|BMCR_FULLDPLX|BMCR_SPEED1000)

static_assert(
	offsetof(rk_dwmac_variant,platform)==0,
	"Rockchip platform data must remain the first variant member"
);

const char*const rk_clock_names[RK_MAX_CLOCKS]={
	[RK_ACLK_MAC]="aclk_mac",
	[RK_PCLK_MAC]="pclk_mac",
	[RK_PCLK_XPCS]="pclk_xpcs",
	[RK_MAC_CLK_TX]="mac_clk_tx",
	[RK_CLK_MAC_SPEED]="clk_mac_speed",
	[RK_CLK_MAC_RX]="mac_clk_rx",
	[RK_CLK_MAC_REF]="clk_mac_ref",
	[RK_CLK_MAC_REFOUT]="clk_mac_refout",
};

bool rk_property_present(of_node*node,const char*name){
	fdt tree=of_node_get_fdt(node);
	int length;
	return tree&&fdt_getprop(tree,node->node,name,&length)!=NULL;
}

bool rk_is_rgmii(phy_interface_t interface){
	return interface==PHY_INTERFACE_MODE_RGMII||
		interface==PHY_INTERFACE_MODE_RGMII_ID||
		interface==PHY_INTERFACE_MODE_RGMII_RXID||
		interface==PHY_INTERFACE_MODE_RGMII_TXID;
}

uint32_t rk_encode_hiword(uint16_t value,uint16_t mask){
	unsigned shift;
	if(!mask)return 0;
	shift=(unsigned)__builtin_ctz((unsigned)mask);
	return ((uint32_t)mask<<16)|(((uint32_t)value<<shift)&mask);
}

int rk_write_gmac(rk_dwmac*dwmac,uint32_t value){
	regmap*map=dwmac->variant->gmac_grf_reg_in_php?
		dwmac->php_grf:dwmac->grf;
	if(map)
		return regmap_write(map,dwmac->gmac_grf_reg,value);
	return ENODEV;
}

int rk_write_clock(rk_dwmac*dwmac,uint32_t value){
	regmap*map=dwmac->variant->clock_grf_reg_in_php?
		dwmac->php_grf:dwmac->grf;
	if(map)
		return regmap_write(map,dwmac->clock_grf_reg,value);
	return ENODEV;
}

int rk_set_rmii_gate(rk_dwmac*dwmac,bool gated){
	if(!dwmac->clock.rmii_gate_en_mask)return 0;
	return rk_write_clock(dwmac,rk_encode_hiword(gated,dwmac->clock.rmii_gate_en_mask));
}

int rk_configure_clock_source(rk_dwmac*dwmac){
	uint32_t value;
	bool io,cru;
	if(!dwmac->clock.io_clksel_io_mask&&!dwmac->clock.io_clksel_cru_mask)return 0;
	io=dwmac->clock_input;
	cru=!io;
	value=rk_encode_hiword(io,dwmac->clock.io_clksel_io_mask)|
		rk_encode_hiword(cru,dwmac->clock.io_clksel_cru_mask);
	return rk_write_clock(dwmac,value);
}

static int rk_speed_clock_rate(int speed,uint64_t*rate){
	if(unlikely(!rate))return EINVAL;
	switch(speed){
		case SPEED_10:*rate=2500000;return 0;
		case SPEED_100:*rate=25000000;return 0;
		case SPEED_1000:*rate=125000000;return 0;
		default:return EINVAL;
	}
}

int rk_set_clk_mac_speed(rk_dwmac*dwmac,int speed){
	uint64_t rate;
	int r;
	if(!dwmac->clocks[RK_CLK_MAC_SPEED])return ENODEV;
	if((r=rk_speed_clock_rate(speed,&rate))!=0)return r;
	return clk_set_rate(dwmac->clocks[RK_CLK_MAC_SPEED],rate);
}

unsigned rk_rgmii_divider(int speed){
	switch(speed){
		case SPEED_10:return 2;
		case SPEED_100:return 3;
		default:return 0;
	}
}

int rk_find_phy_node(device*dev,of_node*out){
	uint32_t phandle;
	const char*property;
	if(!dev||!out)return EINVAL;
	if(rk_property_present(&dev->of,"phy-handle"))property="phy-handle";
	else if(rk_property_present(&dev->of,"phy"))property="phy";
	else return ENOENT;
	if(of_read_u32(&dev->of,property,&phandle)<0)return EINVAL;
	return of_find_node_by_phandle(&dev->of,phandle,out);
}

int rk_optional_syscon(device*dev,const char*property,bool required,regmap**out){
	if(unlikely(!dev||!property||!out))return EINVAL;
	*out=NULL;
	if(!rk_property_present(&dev->of,property))return required?ENOENT:0;
	errno=0;
	*out=syscon_regmap_lookup_by_phandle(dev,property);
	return *out?0:(errno?:EPROBE_DEFER);
}

static uint32_t rk_xpcs_mii_offset(unsigned id){
	return id?RK_XPCS_SR_MII1_BASE+(id-1)*0x10000U:
		RK_XPCS_SR_MII_BASE;
}

static int rk_xpcs_read(rk_dwmac*dwmac,uint32_t reg,uint32_t*value){
	return regmap_read(dwmac->xpcs,(reg*RK_XPCS_APB_INCREMENT)&RK_XPCS_APB_MASK,value);
}

static int rk_xpcs_write(rk_dwmac*dwmac,uint32_t reg,uint16_t value){
	return regmap_write(dwmac->xpcs,(reg*RK_XPCS_APB_INCREMENT)&RK_XPCS_APB_MASK,value);
}

static int rk_xpcs_reset(rk_dwmac*dwmac,unsigned id){
	uint32_t value,base=rk_xpcs_mii_offset(id);
	int r;
	if((r=rk_xpcs_write(dwmac,base+MII_BMCR,BMCR_RESET))!=0)return r;
	for(unsigned retry=0;retry<12;retry++){
		if(sched_is_enabled())task_msleep(50);
		else usleep(50000);
		if((r=rk_xpcs_read(dwmac,base+MII_BMCR,&value))!=0)return r;
		if(!(value&BMCR_RESET))return 0;
	}
	return ETIMEDOUT;
}

int rk_xpcs_setup(rk_dwmac*dwmac,phy_interface_t interface){
	uint32_t value,base;
	uint16_t control;
	unsigned first,last;
	int r;
	if(!dwmac->xpcs)return ENODEV;
	if(interface==PHY_INTERFACE_MODE_QSGMII&&dwmac->id>0)return 0;
	if((r=rk_xpcs_reset(dwmac,(unsigned)dwmac->id))!=0)return r;
	base=rk_xpcs_mii_offset(0);
	if((r=rk_xpcs_write(dwmac,base+RK_XPCS_VR_AN_STATUS,0))!=0)return r;
	if((r=rk_xpcs_write(dwmac,base+RK_XPCS_VR_LINK_TIMER,1))!=0)return r;
	control=interface==PHY_INTERFACE_MODE_SGMII?RK_XPCS_SGMII_AN:RK_XPCS_QSGMII_AN;
	if((r=rk_xpcs_write(dwmac,base+RK_XPCS_VR_AN_CTRL,control))!=0)return r;
	first=interface==PHY_INTERFACE_MODE_QSGMII?0U:(unsigned)dwmac->id;
	last=interface==PHY_INTERFACE_MODE_QSGMII?4U:first+1U;
	for(unsigned i=first;i<last;i++){
		base=rk_xpcs_mii_offset(i);
		if((r=rk_xpcs_read(dwmac,base+RK_XPCS_VR_DIG_CTRL1,&value))!=0)return r;
		control=(uint16_t)(value|RK_XPCS_MAC_AUTO_SW);
		if((r=rk_xpcs_write(dwmac,base+RK_XPCS_VR_DIG_CTRL1,control))!=0)return r;
		if((r=rk_xpcs_write(dwmac,base+MII_BMCR,RK_XPCS_AN_ENABLE))!=0)return r;
	}
	return 0;
}

int rk_integrated_ephy_powerup(rk_dwmac*dwmac){
	int r;
	if((r=regmap_write(dwmac->grf,RK_GRF_MACPHY_CON0,RK_MACPHY_CFG_CLK_50M))!=0)return r;
	if((r=regmap_write(dwmac->grf,RK_GRF_MACPHY_CON0,RK_MACPHY_RMII_MODE))!=0)return r;
	if((r=regmap_write(dwmac->grf,RK_GRF_MACPHY_CON2,RK_MACPHY_ID_HI))!=0)return r;
	if((r=regmap_write(dwmac->grf,RK_GRF_MACPHY_CON3,RK_MACPHY_ID_LO))!=0)return r;
	if(!dwmac->phy_reset)return 0;
	if((r=regmap_write(dwmac->grf,RK_GRF_MACPHY_CON0,RK_MACPHY_DISABLE))!=0)return r;
	if((r=reset_control_assert(dwmac->phy_reset))!=0)return r;
	usleep(15);
	if((r=reset_control_deassert(dwmac->phy_reset))!=0)return r;
	usleep(15);
	if((r=regmap_write(dwmac->grf,RK_GRF_MACPHY_CON0,RK_MACPHY_ENABLE))!=0)return r;
	usleep(30000);
	return 0;
}

int rk_integrated_ephy_powerdown(rk_dwmac*dwmac){
	int first,r;
	first=regmap_write(dwmac->grf,RK_GRF_MACPHY_CON0,RK_MACPHY_DISABLE);
	if(dwmac->phy_reset){
		r=reset_control_assert(dwmac->phy_reset);
		if(r&&!first)first=r;
	}
	return first;
}

int rk_integrated_fephy_powerup(rk_dwmac*dwmac,uint32_t reg){
	uint32_t value=RK_FEPHY_POWERUP|RK_FEPHY_INTERNAL_RMII_SEL|RK_FEPHY_24M_CLK_SEL|RK_FEPHY_PHY_ID;
	int r;
	if(!dwmac->phy_reset)return ENODEV;
	if((r=reset_control_assert(dwmac->phy_reset))!=0)return r;
	usleep(25);
	if((r=regmap_write(dwmac->grf,reg,value))!=0)return r;
	usleep(11000);
	if((r=reset_control_deassert(dwmac->phy_reset))!=0)return r;
	usleep(55000);
	return 0;
}

int rk_integrated_fephy_powerdown(rk_dwmac*dwmac,uint32_t reg){
	return regmap_write(dwmac->grf,reg,RK_FEPHY_SHUTDOWN);
}

#define RK3128_GRF_MAC_CON0 0x0168
#define RK3128_TX_DELAY_ENABLE  RK_BIT(14)
#define RK3128_TX_DELAY_DISABLE RK_CLEAR(14)
#define RK3128_RX_DELAY_ENABLE  RK_BIT(15)
#define RK3128_RX_DELAY_DISABLE RK_CLEAR(15)

int rk3128_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t value=RK_DELAY(RK3128,tx,rx)|RK_FIELD(13,7,rx)|RK_FIELD(6,0,tx);
	return regmap_write(dwmac->grf,RK3128_GRF_MAC_CON0,value);
}

#define RK3228_GRF_CON_MUX  0x0050
#define RK3228_TX_DELAY_ENABLE  RK_BIT(0)
#define RK3228_TX_DELAY_DISABLE RK_CLEAR(0)
#define RK3228_RX_DELAY_ENABLE  RK_BIT(1)
#define RK3228_RX_DELAY_DISABLE RK_CLEAR(1)

int rk3228_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t value=RK_FIELD(13,7,rx)|RK_FIELD(6,0,tx);
	int r;
	if((r=regmap_write(dwmac->grf,RK3228_GRF_MAC_CON1,RK_DELAY(RK3228,tx,rx)))!=0)return r;
	return regmap_write(dwmac->grf,RK3228_GRF_MAC_CON0,value);
}

int rk3228_set_to_rmii(rk_dwmac*dwmac){
	return regmap_write(dwmac->grf,RK3228_GRF_MAC_CON1,RK_BIT(11));
}

int rk3228_integrated_phy_powerup(rk_dwmac*dwmac){
	int r=regmap_write(dwmac->grf,RK3228_GRF_CON_MUX,RK_BIT(15));
	if(r)return r;
	return rk_integrated_ephy_powerup(dwmac);
}

#define RK3288_GRF_SOC_CON3 0x0250
#define RK3288_TX_DELAY_ENABLE  RK_BIT(14)
#define RK3288_TX_DELAY_DISABLE RK_CLEAR(14)
#define RK3288_RX_DELAY_ENABLE  RK_BIT(15)
#define RK3288_RX_DELAY_DISABLE RK_CLEAR(15)

int rk3288_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t value=RK_DELAY(RK3288,tx,rx)|RK_FIELD(13,7,rx)|RK_FIELD(6,0,tx);
	return regmap_write(dwmac->grf,RK3288_GRF_SOC_CON3,value);
}

#define RK3328_GRF_MAC_CON2    0x0908

int rk3328_init(rk_dwmac*dwmac){
	switch(dwmac->id){
		case 0:
			dwmac->gmac_grf_reg=RK3328_GRF_MAC_CON1;
			dwmac->clock_grf_reg=RK3328_GRF_MAC_CON1;
			dwmac->clock.gmii_clk_sel_mask=RK_MASK(12,11);
			return 0;
		case 1:
			dwmac->gmac_grf_reg=RK3328_GRF_MAC_CON2;
			dwmac->clock_grf_reg=RK3328_GRF_MAC_CON2;
			dwmac->supports_rgmii=false;
			return 0;
		default:return EINVAL;
	}
}

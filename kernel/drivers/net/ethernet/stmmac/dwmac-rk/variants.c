/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Rockchip GMAC SoC variant register programming and match data. */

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
#include<kernel/core/driver.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include<platform.h>
#include"../stmmac.h"
#include"dwmac-rk.h"

int rk3328_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t value=RK_FIELD(13,7,rx)|RK_FIELD(6,0,tx);
	int r;
	if((r=regmap_write(dwmac->grf,RK3328_GRF_MAC_CON1,RK_BIT(1)|RK_BIT(0)))!=0)return r;
	return regmap_write(dwmac->grf,RK3328_GRF_MAC_CON0,value);
}

int rk3328_integrated_phy_powerup(rk_dwmac*dwmac){
	int r=regmap_write(dwmac->grf,RK3328_GRF_MACPHY_CON1,RK_BIT(9));
	if(r)return r;
	return rk_integrated_ephy_powerup(dwmac);
}

#define RK3366_GRF_SOC_CON7 0x041c
#define RK3366_TX_DELAY_ENABLE  RK_BIT(7)
#define RK3366_TX_DELAY_DISABLE RK_CLEAR(7)
#define RK3366_RX_DELAY_ENABLE  RK_BIT(15)
#define RK3366_RX_DELAY_DISABLE RK_CLEAR(15)

int rk3366_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t value=RK_DELAY(RK3366,tx,rx)|RK_FIELD(14,8,rx)|RK_FIELD(6,0,tx);
	return regmap_write(dwmac->grf,RK3366_GRF_SOC_CON7,value);
}

#define RK3368_GRF_SOC_CON16 0x0440
#define RK3368_TX_DELAY_ENABLE  RK_BIT(7)
#define RK3368_TX_DELAY_DISABLE RK_CLEAR(7)
#define RK3368_RX_DELAY_ENABLE  RK_BIT(15)
#define RK3368_RX_DELAY_DISABLE RK_CLEAR(15)

int rk3368_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t value=RK_DELAY(RK3368,tx,rx)|RK_FIELD(14,8,rx)|RK_FIELD(6,0,tx);
	return regmap_write(dwmac->grf,RK3368_GRF_SOC_CON16,value);
}

#define RK3399_GRF_SOC_CON6 0xc218
#define RK3399_TX_DELAY_ENABLE  RK_BIT(7)
#define RK3399_TX_DELAY_DISABLE RK_CLEAR(7)
#define RK3399_RX_DELAY_ENABLE  RK_BIT(15)
#define RK3399_RX_DELAY_DISABLE RK_CLEAR(15)

int rk3399_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t value=RK_DELAY(RK3399,tx,rx)|RK_FIELD(14,8,rx)|RK_FIELD(6,0,tx);
	return regmap_write(dwmac->grf,RK3399_GRF_SOC_CON6,value);
}

#define RK3506_GRF_SOC_CON8  0x0020
#define RK3506_GRF_SOC_CON11 0x002c

int rk3506_init(rk_dwmac*dwmac){
	switch(dwmac->id){
		case 0:dwmac->clock_grf_reg=RK3506_GRF_SOC_CON8;return 0;
		case 1:dwmac->clock_grf_reg=RK3506_GRF_SOC_CON11;return 0;
		default:return EINVAL;
	}
}

#define RK3528_VO_GRF_GMAC_CON     0x0018
#define RK3528_VO_GRF_MACPHY_CON0  0x001c
#define RK3528_VPU_GRF_GMAC_CON5   0x0018
#define RK3528_VPU_GRF_GMAC_CON6   0x001c
#define RK3528_TX_DELAY_ENABLE  RK_BIT(14)
#define RK3528_TX_DELAY_DISABLE RK_CLEAR(14)
#define RK3528_RX_DELAY_ENABLE  RK_BIT(15)
#define RK3528_RX_DELAY_DISABLE RK_CLEAR(15)

int rk3528_init(rk_dwmac*dwmac){
	switch(dwmac->id){
		case 0:
			dwmac->clock_grf_reg=RK3528_VO_GRF_GMAC_CON;
			dwmac->clock.rmii_clk_sel_mask=RK_MASK(3,3);
			dwmac->clock.rmii_gate_en_mask=RK_MASK(2,2);
			dwmac->clock.rmii_mode_mask=RK_MASK(1,1);
			dwmac->supports_rgmii=false;
			return 0;
		case 1:
			dwmac->clock_grf_reg=RK3528_VPU_GRF_GMAC_CON5;
			dwmac->clock.io_clksel_io_mask=RK_MASK(12,12);
			dwmac->clock.gmii_clk_sel_mask=RK_MASK(11,10);
			dwmac->clock.rmii_clk_sel_mask=RK_MASK(10,10);
			dwmac->clock.rmii_gate_en_mask=RK_MASK(9,9);
			dwmac->clock.rmii_mode_mask=RK_MASK(8,8);
			return 0;
		default:return EINVAL;
	}
}

int rk3528_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t value=RK_FIELD(15,8,rx)|RK_FIELD(7,0,tx);
	int r;
	if((r=regmap_write(dwmac->grf,RK3528_VPU_GRF_GMAC_CON5,RK_DELAY(RK3528,tx,rx)))!=0)return r;
	return regmap_write(dwmac->grf,RK3528_VPU_GRF_GMAC_CON6,value);
}

int rk3528_integrated_phy_powerup(rk_dwmac*dwmac){
	return rk_integrated_fephy_powerup(dwmac,RK3528_VO_GRF_MACPHY_CON0);
}

int rk3528_integrated_phy_powerdown(rk_dwmac*dwmac){
	return rk_integrated_fephy_powerdown(dwmac,RK3528_VO_GRF_MACPHY_CON0);
}

#define RK3568_GRF_GMAC0_CON0 0x0380
#define RK3568_GRF_GMAC0_CON1 0x0384
#define RK3568_GRF_GMAC1_CON0 0x0388
#define RK3568_GRF_GMAC1_CON1 0x038c

int rk3568_init(rk_dwmac*dwmac){
	switch(dwmac->id){
		case 0:dwmac->gmac_grf_reg=RK3568_GRF_GMAC0_CON1;return 0;
		case 1:dwmac->gmac_grf_reg=RK3568_GRF_GMAC1_CON1;return 0;
		default:return EINVAL;
	}
}

int rk3568_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t con0=dwmac->id?RK3568_GRF_GMAC1_CON0:RK3568_GRF_GMAC0_CON0;
	uint32_t con1=dwmac->id?RK3568_GRF_GMAC1_CON1:RK3568_GRF_GMAC0_CON1;
	uint32_t value=RK_FIELD(14,8,rx)|RK_FIELD(6,0,tx);
	int r;
	if((r=regmap_write(dwmac->grf,con0,value))!=0)return r;
	return regmap_write(dwmac->grf,con1,RK_BIT(1)|RK_BIT(0));
}

static int rk3568_set_to_serial(rk_dwmac*dwmac,phy_interface_t interface){
	uint32_t con1=dwmac->id?RK3568_GRF_GMAC1_CON1:RK3568_GRF_GMAC0_CON1;
	int r=regmap_write(dwmac->grf,con1,RK_BIT(7));
	if(r)return r;
	return rk_xpcs_setup(dwmac,interface);
}

int rk3568_set_to_sgmii(rk_dwmac*dwmac){
	return rk3568_set_to_serial(dwmac,PHY_INTERFACE_MODE_SGMII);
}

int rk3568_set_to_qsgmii(rk_dwmac*dwmac){
	return rk3568_set_to_serial(dwmac,PHY_INTERFACE_MODE_QSGMII);
}

#define RK3576_IOC_GMAC0_CON2 0x6408
#define RK3576_IOC_GMAC1_CON4 0x6410
#define RK3576_GRF_GMAC_CON0  0x0020
#define RK3576_GRF_GMAC_CON1  0x0024
#define RK3576_TX_DELAY_ENABLE  RK_BIT(7)
#define RK3576_TX_DELAY_DISABLE RK_CLEAR(7)
#define RK3576_RX_DELAY_ENABLE  RK_BIT(15)
#define RK3576_RX_DELAY_DISABLE RK_CLEAR(15)

int rk3576_init(rk_dwmac*dwmac){
	switch(dwmac->id){
		case 0:
			dwmac->gmac_grf_reg=RK3576_GRF_GMAC_CON0;
			dwmac->clock_grf_reg=RK3576_GRF_GMAC_CON0;
			return 0;
		case 1:
			dwmac->gmac_grf_reg=RK3576_GRF_GMAC_CON1;
			dwmac->clock_grf_reg=RK3576_GRF_GMAC_CON1;
			return 0;
		default:return EINVAL;
	}
}

int rk3576_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t reg=dwmac->id?RK3576_IOC_GMAC1_CON4:RK3576_IOC_GMAC0_CON2;
	uint32_t delays=RK_DELAY(RK3576,tx,rx);
	uint32_t values=RK_FIELD(14,8,rx)|RK_FIELD(6,0,tx);
	int r;
	if((r=regmap_write(dwmac->php_grf,reg,delays))!=0)return r;
	if((r=regmap_write(dwmac->php_grf,reg+4,delays))!=0)return r;
	if((r=regmap_write(dwmac->php_grf,reg,values))!=0)return r;
	return regmap_write(dwmac->php_grf,reg+4,values);
}

#define RK3588_GRF_GMAC_CON7 0x031c
#define RK3588_GRF_GMAC_CON8 0x0320
#define RK3588_GRF_GMAC_CON9 0x0324

int rk3588_init(rk_dwmac*dwmac){
	switch(dwmac->id){
		case 0:
			dwmac->gmac_phy_intf_sel_mask=RK_MASK(5,3);
			dwmac->clock.io_clksel_cru_mask=RK_MASK(4,4);
			dwmac->clock.gmii_clk_sel_mask=RK_MASK(3,2);
			dwmac->clock.rmii_clk_sel_mask=RK_MASK(2,2);
			dwmac->clock.rmii_gate_en_mask=RK_MASK(1,1);
			dwmac->clock.rmii_mode_mask=RK_MASK(0,0);
			return 0;
		case 1:
			dwmac->gmac_phy_intf_sel_mask=RK_MASK(11,9);
			dwmac->clock.io_clksel_cru_mask=RK_MASK(9,9);
			dwmac->clock.gmii_clk_sel_mask=RK_MASK(8,7);
			dwmac->clock.rmii_clk_sel_mask=RK_MASK(7,7);
			dwmac->clock.rmii_gate_en_mask=RK_MASK(6,6);
			dwmac->clock.rmii_mode_mask=RK_MASK(5,5);
			return 0;
		default:return EINVAL;
	}
}

int rk3588_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t reg=dwmac->id?RK3588_GRF_GMAC_CON9:RK3588_GRF_GMAC_CON8;
	unsigned tx_bit=2U*(unsigned)dwmac->id+2U;
	unsigned rx_bit=tx_bit+1U;
	uint32_t value=RK_FIELD(15,8,rx)|RK_FIELD(7,0,tx);
	int r;
	if((r=regmap_write(dwmac->grf,RK3588_GRF_GMAC_CON7,RK_BIT(rx_bit)|RK_BIT(tx_bit)))!=0)return r;
	return regmap_write(dwmac->grf,reg,value);
}

#define RV1126_GRF_GMAC_CON1 0x0074
#define RV1126_GRF_GMAC_CON2 0x0078

int rv1126_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx){
	uint32_t value=RK_FIELD(14,8,rx)|RK_FIELD(6,0,tx);
	int r;
	if((r=regmap_write(dwmac->grf,RV1126_GRF_GMAC_CON0,RK_BIT(0)|RK_BIT(1)|RK_BIT(2)|RK_BIT(3)))!=0)return r;
	if((r=regmap_write(dwmac->grf,RV1126_GRF_GMAC_CON1,value))!=0)return r;
	return regmap_write(dwmac->grf,RV1126_GRF_GMAC_CON2,value);
}

int rk_parse_properties(rk_dwmac*dwmac){
	char*name;
	uint32_t value;
	dwmac->clock_input=true;
	name=of_read_string(&dwmac->dev->of,"phy-mode",NULL);
	if(!name)name=of_read_string(
		&dwmac->dev->of,"phy-connection-type",NULL
	);
	if(!name)return EINVAL;
	dwmac->interface=phy_interface_by_name(name);
	free(name);
	if(dwmac->interface==PHY_INTERFACE_MODE_NA)return EINVAL;
	name=of_read_string(&dwmac->dev->of,"clock_in_out",NULL);
	if(!name&&rk_property_present(&dwmac->dev->of,"clock_in_out"))
		return EINVAL;
	if(name){
		if(!strcmp(name,"input"))dwmac->clock_input=true;
		else if(!strcmp(name,"output"))dwmac->clock_input=false;
		else{
			free(name);
			return EINVAL;
		}
		free(name);
	}
	dwmac->tx_delay=RK_TX_DELAY_DEFAULT;
	dwmac->rx_delay=RK_RX_DELAY_DEFAULT;
	if(of_read_u32(&dwmac->dev->of,"tx_delay",&value)>=0)
		dwmac->tx_delay=value;
	else if(rk_property_present(&dwmac->dev->of,"tx_delay"))return EINVAL;
	if(of_read_u32(&dwmac->dev->of,"rx_delay",&value)>=0)
		dwmac->rx_delay=value;
	else if(rk_property_present(&dwmac->dev->of,"rx_delay"))return EINVAL;
	if(dwmac->tx_delay>RK_DELAY_MAX||dwmac->rx_delay>RK_DELAY_MAX)
		return ERANGE;
	return 0;
}

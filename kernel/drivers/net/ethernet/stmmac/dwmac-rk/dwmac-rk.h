/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_DRIVERS_NET_ETHERNET_STMMAC_DWMAC_RK_H
#define _KERNEL_DRIVERS_NET_ETHERNET_STMMAC_DWMAC_RK_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<platform.h>
#include"../stmmac.h"

#define RK_PHY_INTF_SEL_RGMII 1U
#define RK_PHY_INTF_SEL_RMII  4U
#define RK_MAX_CLOCKS         8U
#define RK_TX_DELAY_DEFAULT   0x30U
#define RK_RX_DELAY_DEFAULT   0x10U
#define RK_DELAY_MAX          0x7fU

#define RK_MASK(hi,lo) ((uint16_t)BITMASK_SHIFT((hi)-(lo)+1,(lo)))
#define RK_FIELD(hi,lo,val) \
	(((uint32_t)RK_MASK(hi,lo)<<16)|(((uint32_t)(val)<<(lo))&RK_MASK(hi,lo)))
#define RK_BIT(bit)   ((uint32_t)(BIT(bit)|BIT((bit)+16)))
#define RK_CLEAR(bit) ((uint32_t)BIT((bit)+16))
#define RK_DELAY(prefix,tx,rx) \
	((tx?prefix##_TX_DELAY_ENABLE:prefix##_TX_DELAY_DISABLE)|(rx?prefix##_RX_DELAY_ENABLE:prefix##_RX_DELAY_DISABLE))

#define RK3128_GRF_MAC_CON0 0x0168
#define RK3128_GRF_MAC_CON1 0x016c
#define RK3128_TX_DELAY_ENABLE  RK_BIT(14)
#define RK3128_TX_DELAY_DISABLE RK_CLEAR(14)
#define RK3128_RX_DELAY_ENABLE  RK_BIT(15)
#define RK3128_RX_DELAY_DISABLE RK_CLEAR(15)
#define RK3228_GRF_MAC_CON0 0x0900
#define RK3228_GRF_MAC_CON1 0x0904
#define RK3228_GRF_CON_MUX  0x0050
#define RK3228_TX_DELAY_ENABLE  RK_BIT(0)
#define RK3228_TX_DELAY_DISABLE RK_CLEAR(0)
#define RK3228_RX_DELAY_ENABLE  RK_BIT(1)
#define RK3228_RX_DELAY_DISABLE RK_CLEAR(1)
#define RK3288_GRF_SOC_CON1 0x0248
#define RK3288_GRF_SOC_CON3 0x0250
#define RK3288_TX_DELAY_ENABLE  RK_BIT(14)
#define RK3288_TX_DELAY_DISABLE RK_CLEAR(14)
#define RK3288_RX_DELAY_ENABLE  RK_BIT(15)
#define RK3288_RX_DELAY_DISABLE RK_CLEAR(15)
#define RK3328_GRF_MAC_CON0    0x0900
#define RK3328_GRF_MAC_CON1    0x0904
#define RK3328_GRF_MACPHY_CON1 0x0b04
#define RK3366_GRF_SOC_CON6    0x0418
#define RK3368_GRF_SOC_CON15   0x043c
#define RK3399_GRF_SOC_CON5    0xc214
#define RK3588_PHP_GMAC_CON0   0x0008
#define RK3588_PHP_CLK_CON1    0x0070
#define RV1126_GRF_GMAC_CON0   0x0070

typedef struct rk_dwmac rk_dwmac;
typedef struct rk_dwmac_variant rk_dwmac_variant;

typedef struct rk_clock_fields{
	uint16_t io_clksel_cru_mask;
	uint16_t io_clksel_io_mask;
	uint16_t gmii_clk_sel_mask;
	uint16_t rmii_clk_sel_mask;
	uint16_t rmii_gate_en_mask;
	uint16_t rmii_mode_mask;
	uint16_t mac_speed_mask;
}rk_clock_fields;

struct rk_dwmac_variant{
	stmmac_platform_data platform;
	int(*init)(rk_dwmac*dwmac);
	int(*set_to_rgmii)(rk_dwmac*dwmac,unsigned tx_delay,unsigned rx_delay);
	int(*set_to_rmii)(rk_dwmac*dwmac);
	int(*set_to_sgmii)(rk_dwmac*dwmac);
	int(*set_to_qsgmii)(rk_dwmac*dwmac);
	int(*set_speed)(rk_dwmac*dwmac,int speed);
	int(*integrated_phy_powerup)(rk_dwmac*dwmac);
	int(*integrated_phy_powerdown)(rk_dwmac*dwmac);
	uint16_t gmac_grf_reg;
	uint16_t gmac_phy_intf_sel_mask;
	uint16_t gmac_rmii_mode_mask;
	uint16_t clock_grf_reg;
	rk_clock_fields clock;
	bool gmac_grf_reg_in_php;
	bool clock_grf_reg_in_php;
	bool supports_rgmii;
	bool supports_rmii;
	bool php_grf_required;
	bool regs_valid;
	bool integrated_reset_required;
	uint64_t regs[3];
};

enum rk_clock_index{
	RK_ACLK_MAC,
	RK_PCLK_MAC,
	RK_PCLK_XPCS,
	RK_MAC_CLK_TX,
	RK_CLK_MAC_SPEED,
	RK_CLK_MAC_RX,
	RK_CLK_MAC_REF,
	RK_CLK_MAC_REFOUT,
};

struct rk_dwmac{
	device*dev;
	stmmac_priv*stmmac;
	const rk_dwmac_variant*variant;
	phy_interface_t interface;
	int id;
	unsigned tx_delay;
	unsigned rx_delay;
	bool clock_input;
	bool integrated_phy;
	bool supports_rgmii;
	bool supports_rmii;
	bool clocks_enabled;
	bool phy_clock_enabled;
	bool supply_enabled;
	bool serdes_initialized;
	bool serdes_powered;
	bool integrated_powered;
	clk*clocks[RK_MAX_CLOCKS];
	unsigned clock_count;
	clk*phy_clock;
	reset_control*phy_reset;
	regulator*phy_supply;
	phy*serdes;
	device phy_consumer;
	regmap*grf;
	regmap*php_grf;
	regmap*xpcs;
	uint16_t gmac_grf_reg;
	uint16_t gmac_phy_intf_sel_mask;
	uint16_t gmac_rmii_mode_mask;
	uint16_t clock_grf_reg;
	rk_clock_fields clock;
};

extern int rk_dwmac_setup(stmmac_priv*priv);
extern int rk_dwmac_fix_mac_speed(stmmac_priv*priv,int speed);
extern int rk_dwmac_teardown(stmmac_priv*priv);
extern void rk_dwmac_cleanup(stmmac_priv*priv);

#define RK_PLATFORM(hw) { \
	.ops=(hw),\
	.setup=rk_dwmac_setup,\
	.fix_mac_speed=rk_dwmac_fix_mac_speed,\
	.teardown=rk_dwmac_teardown,\
	.cleanup=rk_dwmac_cleanup,\
}

extern bool rk_property_present(of_node*node,const char*name);
extern bool rk_is_rgmii(phy_interface_t interface);
extern const char*const rk_clock_names[RK_MAX_CLOCKS];
extern uint32_t rk_encode_hiword(uint16_t value,uint16_t mask);
extern int rk_write_gmac(rk_dwmac*dwmac,uint32_t value);
extern int rk_write_clock(rk_dwmac*dwmac,uint32_t value);
extern int rk_set_rmii_gate(rk_dwmac*dwmac,bool gated);
extern int rk_configure_clock_source(rk_dwmac*dwmac);
extern unsigned rk_rgmii_divider(int speed);
extern int rk_find_phy_node(device*dev,of_node*out);
extern int rk_optional_syscon(device*dev,const char*property,bool required,regmap**out);
extern int rk_xpcs_setup(rk_dwmac*dwmac,phy_interface_t interface);
extern int rk_set_clk_mac_speed(rk_dwmac*dwmac,int speed);
extern int rk_integrated_ephy_powerup(rk_dwmac*dwmac);
extern int rk_integrated_ephy_powerdown(rk_dwmac*dwmac);
extern int rk_integrated_fephy_powerup(rk_dwmac*dwmac,uint32_t reg);
extern int rk_integrated_fephy_powerdown(rk_dwmac*dwmac,uint32_t reg);
extern int rk_parse_properties(rk_dwmac*dwmac);
extern int rk3128_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3228_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3228_set_to_rmii(rk_dwmac*dwmac);
extern int rk3228_integrated_phy_powerup(rk_dwmac*dwmac);
extern int rk3288_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3328_init(rk_dwmac*dwmac);
extern int rk3328_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3328_integrated_phy_powerup(rk_dwmac*dwmac);
extern int rk3366_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3368_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3399_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3506_init(rk_dwmac*dwmac);
extern int rk3528_init(rk_dwmac*dwmac);
extern int rk3528_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3528_integrated_phy_powerup(rk_dwmac*dwmac);
extern int rk3528_integrated_phy_powerdown(rk_dwmac*dwmac);
extern int rk3568_init(rk_dwmac*dwmac);
extern int rk3568_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3568_set_to_sgmii(rk_dwmac*dwmac);
extern int rk3568_set_to_qsgmii(rk_dwmac*dwmac);
extern int rk3576_init(rk_dwmac*dwmac);
extern int rk3576_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rk3588_init(rk_dwmac*dwmac);
extern int rk3588_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);
extern int rv1126_set_to_rgmii(rk_dwmac*dwmac,unsigned tx,unsigned rx);

extern const rk_dwmac_variant px30_variant;
extern const rk_dwmac_variant rk3128_variant;
extern const rk_dwmac_variant rk3228_variant;
extern const rk_dwmac_variant rk3288_variant;
extern const rk_dwmac_variant rk3308_variant;
extern const rk_dwmac_variant rk3328_variant;
extern const rk_dwmac_variant rk3366_variant;
extern const rk_dwmac_variant rk3368_variant;
extern const rk_dwmac_variant rk3399_variant;
extern const rk_dwmac_variant rk3506_variant;
extern const rk_dwmac_variant rk3528_variant;
extern const rk_dwmac_variant rk3568_variant;
extern const rk_dwmac_variant rk3576_variant;
extern const rk_dwmac_variant rk3588_variant;
extern const rk_dwmac_variant rv1108_variant;
extern const rk_dwmac_variant rv1126_variant;

#endif

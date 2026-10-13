/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Rockchip GMAC platform data for supported SoC variants. */

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include"../stmmac.h"
#include"dwmac-rk.h"

const rk_dwmac_variant px30_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.set_speed=rk_set_clk_mac_speed,
	.gmac_grf_reg=0x0904,
	.gmac_phy_intf_sel_mask=RK_MASK(6,4),
	.clock_grf_reg=0x0904,
	.clock={
		.mac_speed_mask=RK_MASK(2,2),
	},
	.supports_rmii=true,
};

const rk_dwmac_variant rk3128_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.set_to_rgmii=rk3128_set_to_rgmii,
	.gmac_grf_reg=RK3128_GRF_MAC_CON1,
	.gmac_phy_intf_sel_mask=RK_MASK(8,6),
	.gmac_rmii_mode_mask=RK_MASK(14,14),
	.clock_grf_reg=RK3128_GRF_MAC_CON1,
	.clock={
		.gmii_clk_sel_mask=RK_MASK(13,12),
		.rmii_clk_sel_mask=RK_MASK(11,11),
		.mac_speed_mask=RK_MASK(10,10),
	},
	.supports_rmii=true,
};

const rk_dwmac_variant rk3228_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.set_to_rgmii=rk3228_set_to_rgmii,
	.set_to_rmii=rk3228_set_to_rmii,
	.integrated_phy_powerup=rk3228_integrated_phy_powerup,
	.integrated_phy_powerdown=rk_integrated_ephy_powerdown,
	.gmac_grf_reg=RK3228_GRF_MAC_CON1,
	.gmac_phy_intf_sel_mask=RK_MASK(6,4),
	.gmac_rmii_mode_mask=RK_MASK(10,10),
	.clock_grf_reg=RK3228_GRF_MAC_CON1,
	.clock={
		.gmii_clk_sel_mask=RK_MASK(9,8),
		.rmii_clk_sel_mask=RK_MASK(7,7),
		.mac_speed_mask=RK_MASK(2,2),
	},
};

const rk_dwmac_variant rk3288_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.set_to_rgmii=rk3288_set_to_rgmii,
	.gmac_grf_reg=RK3288_GRF_SOC_CON1,
	.gmac_phy_intf_sel_mask=RK_MASK(8,6),
	.gmac_rmii_mode_mask=RK_MASK(14,14),
	.clock_grf_reg=RK3288_GRF_SOC_CON1,
	.clock={
		.gmii_clk_sel_mask=RK_MASK(13,12),
		.rmii_clk_sel_mask=RK_MASK(11,11),
		.mac_speed_mask=RK_MASK(10,10),
	},
	.supports_rmii=true,
};

const rk_dwmac_variant rk3308_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.gmac_grf_reg=0x04a0,
	.gmac_phy_intf_sel_mask=RK_MASK(4,2),
	.clock_grf_reg=0x04a0,
	.clock={
		.mac_speed_mask=RK_MASK(0,0),
	},
	.supports_rmii=true,
};

const rk_dwmac_variant rk3328_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.init=rk3328_init,
	.set_to_rgmii=rk3328_set_to_rgmii,
	.integrated_phy_powerup=rk3328_integrated_phy_powerup,
	.integrated_phy_powerdown=rk_integrated_ephy_powerdown,
	.gmac_phy_intf_sel_mask=RK_MASK(6,4),
	.gmac_rmii_mode_mask=RK_MASK(9,9),
	.clock={
		.rmii_clk_sel_mask=RK_MASK(7,7),
		.mac_speed_mask=RK_MASK(2,2),
	},
	.supports_rmii=true,
	.regs_valid=true,
	.regs={0xff540000ULL,0xff550000ULL,0},
};

const rk_dwmac_variant rk3366_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.set_to_rgmii=rk3366_set_to_rgmii,
	.gmac_grf_reg=RK3366_GRF_SOC_CON6,
	.gmac_phy_intf_sel_mask=RK_MASK(11,9),
	.gmac_rmii_mode_mask=RK_MASK(6,6),
	.clock_grf_reg=RK3366_GRF_SOC_CON6,
	.clock={
		.gmii_clk_sel_mask=RK_MASK(5,4),
		.rmii_clk_sel_mask=RK_MASK(3,3),
		.mac_speed_mask=RK_MASK(7,7),
	},
	.supports_rmii=true,
};

const rk_dwmac_variant rk3368_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.set_to_rgmii=rk3368_set_to_rgmii,
	.gmac_grf_reg=RK3368_GRF_SOC_CON15,
	.gmac_phy_intf_sel_mask=RK_MASK(11,9),
	.gmac_rmii_mode_mask=RK_MASK(6,6),
	.clock_grf_reg=RK3368_GRF_SOC_CON15,
	.clock={
		.gmii_clk_sel_mask=RK_MASK(5,4),
		.rmii_clk_sel_mask=RK_MASK(3,3),
		.mac_speed_mask=RK_MASK(7,7),
	},
	.supports_rmii=true,
};

const rk_dwmac_variant rk3399_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.set_to_rgmii=rk3399_set_to_rgmii,
	.gmac_grf_reg=RK3399_GRF_SOC_CON5,
	.gmac_phy_intf_sel_mask=RK_MASK(11,9),
	.gmac_rmii_mode_mask=RK_MASK(6,6),
	.clock_grf_reg=RK3399_GRF_SOC_CON5,
	.clock={
		.gmii_clk_sel_mask=RK_MASK(5,4),
		.rmii_clk_sel_mask=RK_MASK(3,3),
		.mac_speed_mask=RK_MASK(7,7),
	},
	.supports_rmii=true,
};

const rk_dwmac_variant rk3506_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac4_ops),
	.init=rk3506_init,
	.clock={
		.io_clksel_io_mask=RK_MASK(5,5),
		.rmii_clk_sel_mask=RK_MASK(3,3),
		.rmii_gate_en_mask=RK_MASK(2,2),
		.rmii_mode_mask=RK_MASK(1,1),
	},
	.supports_rmii=true,
	.regs_valid=true,
	.regs={0xff4c8000ULL,0xff4d0000ULL,0},
};

const rk_dwmac_variant rk3528_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac4_ops),
	.init=rk3528_init,
	.set_to_rgmii=rk3528_set_to_rgmii,
	.integrated_phy_powerup=rk3528_integrated_phy_powerup,
	.integrated_phy_powerdown=rk3528_integrated_phy_powerdown,
	.supports_rmii=true,
	.regs_valid=true,
	.integrated_reset_required=true,
	.regs={0xffbd0000ULL,0xffbe0000ULL,0},
};

const rk_dwmac_variant rk3568_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac4_ops),
	.init=rk3568_init,
	.set_to_rgmii=rk3568_set_to_rgmii,
	.set_to_sgmii=rk3568_set_to_sgmii,
	.set_to_qsgmii=rk3568_set_to_qsgmii,
	.set_speed=rk_set_clk_mac_speed,
	.gmac_phy_intf_sel_mask=RK_MASK(6,4),
	.supports_rmii=true,
	.regs_valid=true,
	.regs={0xfe2a0000ULL,0xfe010000ULL,0},
};

const rk_dwmac_variant rk3576_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac4_ops),
	.init=rk3576_init,
	.set_to_rgmii=rk3576_set_to_rgmii,
	.gmac_rmii_mode_mask=RK_MASK(3,3),
	.clock={
		.io_clksel_io_mask=RK_MASK(7,7),
		.gmii_clk_sel_mask=RK_MASK(6,5),
		.rmii_clk_sel_mask=RK_MASK(5,5),
		.rmii_gate_en_mask=RK_MASK(4,4),
	},
	.supports_rmii=true,
	.php_grf_required=true,
	.regs_valid=true,
	.regs={0x2a220000ULL,0x2a230000ULL,0},
};

const rk_dwmac_variant rk3588_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac4_ops),
	.init=rk3588_init,
	.set_to_rgmii=rk3588_set_to_rgmii,
	.gmac_grf_reg=RK3588_PHP_GMAC_CON0,
	.gmac_grf_reg_in_php=true,
	.clock_grf_reg=RK3588_PHP_CLK_CON1,
	.clock_grf_reg_in_php=true,
	.supports_rmii=true,
	.php_grf_required=true,
	.regs_valid=true,
	.regs={0xfe1b0000ULL,0xfe1c0000ULL,0},
};

const rk_dwmac_variant rv1108_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac1000_ops),
	.gmac_grf_reg=0x0900,
	.gmac_phy_intf_sel_mask=RK_MASK(6,4),
	.clock_grf_reg=0x0900,
	.clock={
		.rmii_clk_sel_mask=RK_MASK(7,7),
		.mac_speed_mask=RK_MASK(2,2),
	},
	.supports_rmii=true,
};

const rk_dwmac_variant rv1126_variant={
	.platform=RK_PLATFORM(&stmmac_dwmac4_ops),
	.set_to_rgmii=rv1126_set_to_rgmii,
	.set_speed=rk_set_clk_mac_speed,
	.gmac_grf_reg=RV1126_GRF_GMAC_CON0,
	.gmac_phy_intf_sel_mask=RK_MASK(6,4),
	.supports_rmii=true,
};

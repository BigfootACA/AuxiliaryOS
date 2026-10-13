/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_H

#include<defines.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>

#define ROCKCHIP_COMBPHY_MAX_CLOCKS 8U

struct rockchip_combphy_priv;

struct combphy_reg{
	u16 offset;
	u16 bitend;
	u16 bitstart;
	u16 disable;
	u16 enable;
};

struct rockchip_combphy_grfcfg{
	struct combphy_reg pcie_mode_set;
	struct combphy_reg usb_mode_set;
	struct combphy_reg sgmii_mode_set;
	struct combphy_reg qsgmii_mode_set;
	struct combphy_reg pipe_rxterm_set;
	struct combphy_reg pipe_txelec_set;
	struct combphy_reg pipe_txcomp_set;
	struct combphy_reg pipe_clk_24m;
	struct combphy_reg pipe_clk_25m;
	struct combphy_reg pipe_clk_100m;
	struct combphy_reg pipe_phymode_sel;
	struct combphy_reg pipe_rate_sel;
	struct combphy_reg pipe_rxterm_sel;
	struct combphy_reg pipe_txelec_sel;
	struct combphy_reg pipe_txcomp_sel;
	struct combphy_reg pipe_clk_ext;
	struct combphy_reg pipe_sel_usb;
	struct combphy_reg pipe_sel_qsgmii;
	struct combphy_reg pipe_phy_status;
	struct combphy_reg con0_for_pcie;
	struct combphy_reg con1_for_pcie;
	struct combphy_reg con2_for_pcie;
	struct combphy_reg con3_for_pcie;
	struct combphy_reg con0_for_sata;
	struct combphy_reg con1_for_sata;
	struct combphy_reg con2_for_sata;
	struct combphy_reg con3_for_sata;
	struct combphy_reg pipe_con0_for_sata;
	struct combphy_reg pipe_con1_for_sata;
	struct combphy_reg pipe_xpcs_phy_ready;
	struct combphy_reg pipe_pcie1l0_sel;
	struct combphy_reg pipe_pcie1l1_sel;
	struct combphy_reg u3otg0_port_en;
	struct combphy_reg u3otg1_port_en;
};

struct rockchip_combphy_cfg{
	unsigned num_phys;
	unsigned phy_ids[3];
	const struct rockchip_combphy_grfcfg*grfcfg;
	int(*combphy_cfg)(struct rockchip_combphy_priv*priv);
};

struct rockchip_combphy_priv{
	u8 type;
	int id;
	uint8_t*mmio;
	size_t mmio_length;
	unsigned num_clks;
	clk*clks[ROCKCHIP_COMBPHY_MAX_CLOCKS];
	device*dev;
	regmap*pipe_grf;
	regmap*phy_grf;
	reset_control*phy_rst;
	regulator*supply;
	const struct rockchip_combphy_cfg*cfg;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	clk*refclk;
	bool enable_ssc;
	bool ext_refclk;
	bool initialized;
	bool provider_registered;
};

extern const phy_ops rockchip_combphy_ops;
extern phy*rockchip_combphy_xlate(phy_provider*provider,const uint32_t*args,unsigned count);
extern size_t rockchip_combphy_minimum_size(const struct rockchip_combphy_cfg*cfg);
extern const of_match rockchip_combphy_of_match[];

#endif

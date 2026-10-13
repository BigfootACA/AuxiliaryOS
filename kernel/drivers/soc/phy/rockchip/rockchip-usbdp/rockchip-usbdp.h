/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_ROCKCHIP_USBDP_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_ROCKCHIP_USBDP_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/gpio.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<kernel/usb/typec.h>
#include<platform.h>

#define RK_UDPHY_PMA                    0x8000U
#define RK_UDPHY_PMA_MAX_REG            0x20dcU
#define RK_UDPHY_MAX_CLOCKS             4U
#define RK_UDPHY_MAX_RESETS             5U
#define RK_UDPHY_USB3_PHY               0U
#define RK_UDPHY_DP_PHY                 1U
#define PHY_TYPE_USB3                   4U
#define PHY_TYPE_DP                     6U

#define RK_GENMASK(_high,_low) ((uint32_t)BITMASK_SHIFT((_high)-(_low)+1,(_low)))
#define RK_FIELD_SHIFT(_mask) ((unsigned)__builtin_ctz((uint32_t)(_mask)))
#define RK_FIELD_PREP(_mask,_value) ((((uint32_t)(_value))<<RK_FIELD_SHIFT(_mask))&(uint32_t)(_mask))
#define RK_FIELD_GET(_mask,_value) ((((uint32_t)(_value))&(uint32_t)(_mask))>>RK_FIELD_SHIFT(_mask))

#define DP_AUX_DIN_SEL                   BIT(9)
#define DP_AUX_DOUT_SEL                  BIT(8)
#define DP_LANE_SEL_ALL                  RK_GENMASK(7,0)

#define CMN_LANE_MUX_AND_EN_OFFSET       0x0288U
#define CMN_DP_LANE_MUX_N(_n)            BIT((_n)+4U)
#define CMN_DP_LANE_MUX_ALL              RK_GENMASK(7,4)
#define CMN_DP_LANE_EN_ALL               RK_GENMASK(3,0)
#define CMN_DP_LINK_OFFSET               0x028cU
#define CMN_DP_TX_LINK_BW                RK_GENMASK(6,5)
#define CMN_SSC_EN_OFFSET                0x02d0U
#define CMN_ROPLL_SSC_EN                 BIT(1)
#define CMN_ANA_LCPLL_DONE_OFFSET        0x0350U
#define CMN_ANA_LCPLL_LOCK_DONE          BIT(7)
#define CMN_ANA_LCPLL_AFC_DONE           BIT(6)
#define CMN_ANA_ROPLL_DONE_OFFSET        0x0354U
#define CMN_ANA_ROPLL_LOCK_DONE          BIT(1)
#define CMN_ANA_ROPLL_AFC_DONE           BIT(0)
#define CMN_DP_RSTN_OFFSET               0x038cU
#define CMN_DP_INIT_RSTN                 BIT(3)
#define CMN_DP_CMN_RSTN                  BIT(2)
#define TRSV_ANA_TX_CLK_OFFSET_N(_n)     (0x0854U+(_n)*0x0800U)
#define LN_ANA_TX_SER_TXCLK_INV          BIT(1)
#define TRSV_LN0_MON_RX_CDR_DONE_OFFSET  0x0b84U
#define TRSV_LN0_MON_RX_CDR_LOCK_DONE    BIT(0)
#define TRSV_LN2_MON_RX_CDR_DONE_OFFSET  0x1b84U
#define TRSV_LN2_MON_RX_CDR_LOCK_DONE    BIT(0)

#define BIT_WRITEABLE_SHIFT              16U
#define PHY_AUX_DP_DATA_POL_NORMAL       0U
#define PHY_AUX_DP_DATA_POL_INVERT       1U
#define PHY_LANE_MUX_USB                 0U
#define PHY_LANE_MUX_DP                  1U

enum rk_udphy_bw{
	DP_BW_RBR,
	DP_BW_HBR,
	DP_BW_HBR2,
	DP_BW_HBR3,
};

enum rk_udphy_mode{
	UDPHY_MODE_NONE=0,
	UDPHY_MODE_USB=BIT(0),
	UDPHY_MODE_DP=BIT(1),
	UDPHY_MODE_DP_USB=BIT(0)|BIT(1),
};

enum rk_udphy_reset_id{
	UDPHY_RESET_INIT,
	UDPHY_RESET_CMN,
	UDPHY_RESET_LANE,
	UDPHY_RESET_PCS_APB,
	UDPHY_RESET_PMA_APB,
};

typedef struct rk_udphy_grf_reg{
	uint32_t offset;
	uint32_t disable;
	uint32_t enable;
}rk_udphy_grf_reg;

#define RK_UDPHY_GRF_REG(_offset,_high,_low,_disable,_enable) { \
	.offset=(_offset), \
	.disable=RK_FIELD_PREP(RK_GENMASK((_high),(_low)),(_disable))|(RK_GENMASK((_high),(_low))<<BIT_WRITEABLE_SHIFT), \
	.enable=RK_FIELD_PREP(RK_GENMASK((_high),(_low)),(_enable))|(RK_GENMASK((_high),(_low))<<BIT_WRITEABLE_SHIFT), \
}

typedef struct rk_udphy_grf_cfg{
	rk_udphy_grf_reg bvalid_phy_con;
	rk_udphy_grf_reg bvalid_grf_con;
	rk_udphy_grf_reg usb3otg0_cfg;
	rk_udphy_grf_reg usb3otg1_cfg;
	rk_udphy_grf_reg low_pwrn;
	rk_udphy_grf_reg rx_lfps;
}rk_udphy_grf_cfg;

typedef struct rk_udphy_vogrf_cfg{
	rk_udphy_grf_reg hpd_trigger;
	uint32_t dp_lane_reg;
}rk_udphy_vogrf_cfg;

typedef struct rk_udphy_dp_tx_drv_ctrl{
	uint32_t trsv_reg0204;
	uint32_t trsv_reg0205;
	uint32_t trsv_reg0206;
	uint32_t trsv_reg0207;
}rk_udphy_dp_tx_drv_ctrl;

typedef struct rk_udphy_reg_sequence{
	uint32_t reg;
	uint32_t value;
}rk_udphy_reg_sequence;

typedef struct rk_udphy_cfg{
	unsigned num_phys;
	uint64_t phy_ids[2];
	rk_udphy_grf_cfg grfcfg;
	rk_udphy_vogrf_cfg vogrfcfg[2];
	const rk_udphy_dp_tx_drv_ctrl(*dp_tx_ctrl_cfg[4])[4];
	const rk_udphy_dp_tx_drv_ctrl(*dp_tx_ctrl_cfg_typec[4])[4];
}rk_udphy_cfg;

typedef struct rk_udphy{
	device*dev;
	const rk_udphy_cfg*cfg;
	regmap*pma;
	regmap*u2phygrf;
	regmap*udphygrf;
	regmap*usbgrf;
	regmap*vogrf;
	clk*clks[RK_UDPHY_MAX_CLOCKS];
	clk*refclk;
	reset_control*resets[RK_UDPHY_MAX_RESETS];
	regulator*supply;
	gpio_desc*sbu1_dc_gpio;
	gpio_desc*sbu2_dc_gpio;
	mutex lock;
	uint32_t lane_mux_sel[4];
	uint32_t dp_lane_sel[4];
	uint32_t dp_aux_dout_sel;
	uint32_t dp_aux_din_sel;
	phy_configure_opts_dp dp_opts;
	unsigned id;
	uint8_t mode;
	uint8_t status;
	uint8_t hw_mode;
	uint8_t bw;
	bool flip;
	bool mode_change;
	bool typec_dynamic;
	bool high_speed_only;
	bool dp_in_use;
	bool clocks_on;
	bool supply_on;
	bool resources_on;
	bool boot_active;
	phy usb3_phy;
	phy dp_phy;
	phy*phys[2];
	phy_provider provider;
	typec_switch_dev*orientation_switch;
	typec_mux_dev*mode_mux;
}rk_udphy;

extern const rk_udphy_cfg rk3576_udphy_cfg;
extern const rk_udphy_cfg rk3588_udphy_cfg;
extern const phy_ops rk_udphy_usb3_ops;
extern const phy_ops rk_udphy_dp_ops;
extern bool rk_udphy_property_present(device*dev,const char*name);
extern int rk_udphy_grf_write(regmap*map,const rk_udphy_grf_reg*reg,bool enable);
extern int rk_udphy_poll(rk_udphy*udphy,uint32_t reg,uint32_t mask,uint32_t expected,unsigned interval_us,unsigned timeout_us,uint32_t*last);
extern int rk_udphy_reset_assert_all(rk_udphy*udphy);
extern int rk_udphy_reset_deassert_all(rk_udphy*udphy);
extern int rk_udphy_enable_clocks(rk_udphy*udphy);
extern void rk_udphy_disable_clocks(rk_udphy*udphy);
extern int rk_udphy_supply_enable(rk_udphy*udphy);
extern void rk_udphy_supply_disable(rk_udphy*udphy);
extern int rk_udphy_u3_port_disable(rk_udphy*udphy,bool disable);
extern int rk_udphy_usb_bvalid_enable(rk_udphy*udphy,bool enable);
extern int rk_udphy_dp_hpd_event_trigger(rk_udphy*udphy,bool hpd);
extern int rk_udphy_dplane_select(rk_udphy*udphy);
extern unsigned rk_udphy_dplane_count(const rk_udphy*udphy);
extern int rk_udphy_dplane_enable(rk_udphy*udphy,unsigned lanes);
extern int rk_udphy_setup(rk_udphy*udphy);
extern void rk_udphy_disable(rk_udphy*udphy);
extern int rk_udphy_register_typec(rk_udphy*udphy);
extern void rk_udphy_unregister_typec(rk_udphy*udphy);

#endif

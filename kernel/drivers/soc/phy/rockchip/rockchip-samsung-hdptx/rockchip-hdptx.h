/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Rockchip Samsung HDMI/eDP transmitter PHY, adapted from Linux mainline.
 */

#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_ROCKCHIP_HDPTX_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_ROCKCHIP_HDPTX_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<limits.h>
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
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/reset.h>
#include<platform.h>

#define GENMASK(_high,_low) \
	((uint32_t)BITMASK_SHIFT((_high)-(_low)+1U,(_low)))
#define FIELD_SHIFT(_mask) ((unsigned)__builtin_ctz((uint32_t)(_mask)))
#define FIELD_PREP(_mask,_value) \
	((((uint32_t)(_value))<<FIELD_SHIFT(_mask))&(uint32_t)(_mask))
#define FIELD_GET(_mask,_value) \
	((((uint32_t)(_value))&(uint32_t)(_mask))>>FIELD_SHIFT(_mask))
#define DIV_ROUND_UP_ULL(_n,_d) (((uint64_t)(_n)+(uint64_t)(_d)-1U)/(uint64_t)(_d))
#define DIV_ROUND_CLOSEST_ULL(_n,_d) \
	(((uint64_t)(_n)+(uint64_t)(_d)/2U)/(uint64_t)(_d))

#define GRF_HDPTX_CON0   0x00
#define LC_REF_CLK_SEL   BIT(11)
#define HDPTX_I_PLL_EN   BIT(7)
#define HDPTX_I_BIAS_EN   BIT(6)
#define HDPTX_I_BGR_EN   BIT(5)
#define HDPTX_MODE_SEL   BIT(0)
#define GRF_HDPTX_STATUS  0x80
#define HDPTX_O_PLL_LOCK_DONE  BIT(3)
#define HDPTX_O_PHY_CLK_RDY  BIT(2)
#define HDPTX_O_PHY_RDY   BIT(1)
#define HDPTX_O_SB_RDY   BIT(0)

#define HDPTX_REG(_n, _min, _max) ((0x##_n) * 4U)

#define CMN_REG(n)   HDPTX_REG(n, 0000, 00a7)
#define SB_REG(n)   HDPTX_REG(n, 0100, 0129)
#define LNTOP_REG(n)   HDPTX_REG(n, 0200, 0229)
#define LANE_REG(n)   HDPTX_REG(n, 0300, 062d)

/* CMN_REG(0008) */
#define OVRD_LCPLL_EN_MASK  BIT(7)
#define LCPLL_EN_MASK   BIT(6)
#define LCPLL_LCVCO_MODE_EN_MASK BIT(4)
/* CMN_REG(001e) */
#define LCPLL_PI_EN_MASK  BIT(5)
#define LCPLL_100M_CLK_EN_MASK  BIT(0)
/* CMN_REG(0025) */
#define LCPLL_PMS_IQDIV_RSTN_MASK BIT(4)
/* CMN_REG(0028) */
#define LCPLL_SDC_FRAC_EN_MASK  BIT(2)
#define LCPLL_SDC_FRAC_RSTN_MASK BIT(0)
/* CMN_REG(002d) */
#define LCPLL_SDC_N_MASK  GENMASK(3, 1)
/* CMN_REG(002e) */
#define LCPLL_SDC_NUMBERATOR_MASK GENMASK(5, 0)
/* CMN_REG(002f) */
#define LCPLL_SDC_DENOMINATOR_MASK GENMASK(7, 2)
#define LCPLL_SDC_NDIV_RSTN_MASK BIT(0)
/* CMN_REG(003c) */
#define ANA_LCPLL_RESERVED7_MASK BIT(7)
/* CMN_REG(003d) */
#define OVRD_ROPLL_EN_MASK  BIT(7)
#define ROPLL_EN_MASK   BIT(6)
#define ROPLL_LCVCO_EN_MASK  BIT(4)
/* CMN_REG(0046) */
#define ROPLL_ANA_CPP_CTRL_COARSE_MASK GENMASK(7, 4)
#define ROPLL_ANA_CPP_CTRL_FINE_MASK GENMASK(3, 0)
/* CMN_REG(0047) */
#define ROPLL_ANA_LPF_C_SEL_COARSE_MASK GENMASK(5, 3)
#define ROPLL_ANA_LPF_C_SEL_FINE_MASK GENMASK(2, 0)
/* CMN_REG(004e) */
#define ROPLL_PI_EN_MASK  BIT(5)
/* CMN_REG(0051) */
#define ROPLL_PMS_MDIV_MASK  GENMASK(7, 0)
/* CMN_REG(0055) */
#define ROPLL_PMS_MDIV_AFC_MASK  GENMASK(7, 0)
/* CMN_REG(0059) */
#define ANA_ROPLL_PMS_PDIV_MASK  GENMASK(7, 4)
#define ANA_ROPLL_PMS_REFDIV_MASK GENMASK(3, 0)
/* CMN_REG(005a) */
#define ROPLL_PMS_SDIV_RBR_MASK  GENMASK(7, 4)
#define ROPLL_PMS_SDIV_HBR_MASK  GENMASK(3, 0)
/* CMN_REG(005b) */
#define ROPLL_PMS_SDIV_HBR2_MASK GENMASK(7, 4)
/* CMN_REG(005c) */
#define ROPLL_PMS_IQDIV_RSTN_MASK BIT(5)
/* CMN_REG(005e) */
#define ROPLL_SDM_EN_MASK  BIT(6)
#define OVRD_ROPLL_SDM_RSTN_MASK BIT(5)
#define ROPLL_SDM_RSTN_MASK  BIT(4)
#define ROPLL_SDC_FRAC_EN_RBR_MASK BIT(3)
#define ROPLL_SDC_FRAC_EN_HBR_MASK BIT(2)
#define ROPLL_SDC_FRAC_EN_HBR2_MASK BIT(1)
#define ROPLL_SDM_FRAC_EN_HBR3_MASK BIT(0)
/* CMN_REG(005f) */
#define OVRD_ROPLL_SDC_RSTN_MASK BIT(5)
#define ROPLL_SDC_RSTN_MASK  BIT(4)
/* CMN_REG(0060)  */
#define ROPLL_SDM_DENOMINATOR_MASK GENMASK(7, 0)
/* CMN_REG(0064) */
#define ROPLL_SDM_NUM_SIGN_RBR_MASK BIT(3)
#define ROPLL_SDM_NUM_SIGN_HBR_MASK BIT(2)
#define ROPLL_SDM_NUM_SIGN_HBR2_MASK BIT(1)
/* CMN_REG(0065) */
#define ROPLL_SDM_NUM_MASK  GENMASK(7, 0)
/* CMN_REG(0069) */
#define ROPLL_SDC_N_RBR_MASK  GENMASK(2, 0)
/* CMN_REG(006a) */
#define ROPLL_SDC_N_HBR_MASK  GENMASK(5, 3)
#define ROPLL_SDC_N_HBR2_MASK  GENMASK(2, 0)
/* CMN_REG(006b) */
#define ROPLL_SDC_N_HBR3_MASK  GENMASK(3, 1)
/* CMN_REG(006c) */
#define ROPLL_SDC_NUM_MASK  GENMASK(5, 0)
/* cmn_reg0070 */
#define ROPLL_SDC_DENO_MASK  GENMASK(5, 0)
/* CMN_REG(0074) */
#define OVRD_ROPLL_SDC_NDIV_RSTN_MASK BIT(3)
#define ROPLL_SDC_NDIV_RSTN_MASK BIT(2)
#define OVRD_ROPLL_SSC_EN_MASK  BIT(1)
#define ROPLL_SSC_EN_MASK  BIT(0)
/* CMN_REG(0075) */
#define ANA_ROPLL_SSC_FM_DEVIATION_MASK GENMASK(5, 0)
/* CMN_REG(0076) */
#define ANA_ROPLL_SSC_FM_FREQ_MASK GENMASK(6, 2)
/* CMN_REG(0077) */
#define ANA_ROPLL_SSC_CLK_DIV_SEL_MASK GENMASK(6, 3)
/* CMN_REG(0081) */
#define OVRD_PLL_CD_CLK_EN_MASK  BIT(8)
#define ANA_PLL_CD_TX_SER_RATE_SEL_MASK BIT(3)
#define ANA_PLL_CD_HSCLK_WEST_EN_MASK BIT(1)
#define ANA_PLL_CD_HSCLK_EAST_EN_MASK BIT(0)
/* CMN_REG(0082) */
#define ANA_PLL_CD_VREG_GAIN_CTRL_MASK GENMASK(3, 0)
/* CMN_REG(0083) */
#define ANA_PLL_CD_VREG_ICTRL_MASK GENMASK(6, 5)
/* CMN_REG(0084) */
#define PLL_LCRO_CLK_SEL_MASK  BIT(5)
/* CMN_REG(0085) */
#define ANA_PLL_SYNC_LOSS_DET_MODE_MASK GENMASK(1, 0)
/* CMN_REG(0086) */
#define PLL_PCG_POSTDIV_SEL_MASK GENMASK(7, 4)
#define PLL_PCG_CLK_SEL_MASK  GENMASK(3, 1)
#define PLL_PCG_CLK_EN_MASK  BIT(0)
/* CMN_REG(0087) */
#define ANA_PLL_FRL_MODE_EN_MASK BIT(3)
#define ANA_PLL_TX_HS_CLK_EN_MASK BIT(2)
/* CMN_REG(0089) */
#define LCPLL_ALONE_MODE_MASK  BIT(1)
/* CMN_REG(0095) */
#define DP_TX_LINK_BW_MASK  GENMASK(1, 0)
/* CMN_REG(0097) */
#define DIG_CLK_SEL_MASK  BIT(1)
#define LCPLL_REF   BIT(1)
#define ROPLL_REF   0
/* CMN_REG(0099) */
#define SSC_EN_MASK   GENMASK(7, 6)
#define CMN_ROPLL_ALONE_MODE_MASK BIT(2)
#define ROPLL_ALONE_MODE  BIT(2)
/* CMN_REG(009a) */
#define HS_SPEED_SEL_MASK  BIT(0)
#define DIV_10_CLOCK   BIT(0)
/* CMN_REG(009b) */
#define LS_SPEED_SEL_MASK  BIT(4)
#define LINK_SYMBOL_CLOCK  BIT(4)
#define LINK_SYMBOL_CLOCK1_2  0

/* SB_REG(0102) */
#define OVRD_SB_RXTERM_EN_MASK  BIT(5)
#define SB_RXTERM_EN_MASK  BIT(4)
#define ANA_SB_RXTERM_OFFSP_MASK GENMASK(3, 0)
/* SB_REG(0103) */
#define ANA_SB_RXTERM_OFFSN_MASK GENMASK(6, 3)
#define OVRD_SB_RX_RESCAL_DONE_MASK BIT(1)
#define SB_RX_RESCAL_DONE_MASK  BIT(0)
/* SB_REG(0104) */
#define OVRD_SB_EN_MASK   BIT(5)
#define SB_EN_MASK   BIT(4)
#define OVRD_SB_AUX_EN_MASK  BIT(1)
#define SB_AUX_EN_MASK   BIT(0)
/* SB_REG(0105) */
#define OVRD_SB_EARC_CMDC_EN_MASK BIT(6)
#define SB_EARC_CMDC_EN_MASK  BIT(5)
#define ANA_SB_TX_HLVL_PROG_MASK GENMASK(2, 0)
/* SB_REG(0106) */
#define ANA_SB_TX_LLVL_PROG_MASK GENMASK(6, 4)
/* SB_REG(0109) */
#define ANA_SB_DMRX_AFC_DIV_RATIO_MASK GENMASK(2, 0)
/* SB_REG(010d) */
#define ANA_SB_DMRX_LPBK_DATA_MASK BIT(4)
/* SB_REG(010f) */
#define OVRD_SB_VREG_EN_MASK  BIT(7)
#define SB_VREG_EN_MASK   BIT(6)
#define OVRD_SB_VREG_LPF_BYPASS_MASK BIT(5)
#define SB_VREG_LPF_BYPASS_MASK  BIT(4)
#define ANA_SB_VREG_GAIN_CTRL_MASK GENMASK(3, 0)
/* SB_REG(0110) */
#define ANA_SB_VREG_OUT_SEL_MASK BIT(1)
#define ANA_SB_VREG_REF_SEL_MASK BIT(0)
/* SB_REG(0113) */
#define SB_RX_RCAL_OPT_CODE_MASK GENMASK(5, 4)
#define SB_RX_RTERM_CTRL_MASK  GENMASK(3, 0)
/* SB_REG(0114) */
#define SB_TG_SB_EN_DELAY_TIME_MASK GENMASK(5, 3)
#define SB_TG_RXTERM_EN_DELAY_TIME_MASK GENMASK(2, 0)
/* SB_REG(0115) */
#define SB_READY_DELAY_TIME_MASK GENMASK(5, 3)
#define SB_TG_OSC_EN_DELAY_TIME_MASK GENMASK(2, 0)
/* SB_REG(0116) */
#define AFC_RSTN_DELAY_TIME_MASK GENMASK(6, 4)
/* SB_REG(0117) */
#define FAST_PULSE_TIME_MASK  GENMASK(3, 0)
/* SB_REG(0118) */
#define SB_TG_EARC_DMRX_RECVRD_CLK_CNT_MASK GENMASK(7, 0)
/* SB_REG(011a) */
#define SB_TG_CNT_RUN_NO_7_0_MASK GENMASK(7, 0)
/* SB_REG(011b) */
#define SB_EARC_SIG_DET_BYPASS_MASK BIT(4)
#define SB_AFC_TOL_MASK   GENMASK(3, 0)
/* SB_REG(011c) */
#define SB_AFC_STB_NUM_MASK  GENMASK(3, 0)
/* SB_REG(011d) */
#define SB_TG_OSC_CNT_MIN_MASK  GENMASK(7, 0)
/* SB_REG(011e) */
#define SB_TG_OSC_CNT_MAX_MASK  GENMASK(7, 0)
/* SB_REG(011f) */
#define SB_PWM_AFC_CTRL_MASK  GENMASK(7, 2)
#define SB_RCAL_RSTN_MASK  BIT(1)
/* SB_REG(0120) */
#define SB_AUX_EN_IN_MASK  BIT(7)
#define SB_EARC_EN_MASK   BIT(1)
#define SB_EARC_AFC_EN_MASK  BIT(2)
/* SB_REG(0123) */
#define OVRD_SB_READY_MASK  BIT(5)
#define SB_READY_MASK   BIT(4)

/* LNTOP_REG(0200) */
#define PROTOCOL_SEL_MASK  BIT(2)
#define HDMI_MODE   BIT(2)
#define HDMI_TMDS_FRL_SEL  BIT(1)
/* LNTOP_REG(0206) */
#define DATA_BUS_WIDTH_MASK  GENMASK(2, 1)
#define DATA_BUS_WIDTH_SEL_MASK  BIT(0)
#define DATA_BUS_36_40   BIT(0)
/* LNTOP_REG(0207) */
#define LANE_EN_MASK   0xf
#define ALL_LANE_EN   0xf

/* LANE_REG(0301) */
#define OVRD_LN_TX_DRV_EI_EN_MASK BIT(7)
#define LN_TX_DRV_EI_EN_MASK  BIT(6)
/* LANE_REG(0303) */
#define OVRD_LN_TX_DRV_LVL_CTRL_MASK BIT(5)
#define LN_TX_DRV_LVL_CTRL_MASK  GENMASK(4, 0)
/* LANE_REG(0304)  */
#define OVRD_LN_TX_DRV_POST_LVL_CTRL_MASK BIT(4)
#define LN_TX_DRV_POST_LVL_CTRL_MASK GENMASK(3, 0)
/* LANE_REG(0305) */
#define OVRD_LN_TX_DRV_PRE_LVL_CTRL_MASK BIT(6)
#define LN_TX_DRV_PRE_LVL_CTRL_MASK GENMASK(5, 2)
/* LANE_REG(0306) */
#define LN_ANA_TX_DRV_IDRV_IDN_CTRL_MASK GENMASK(7, 5)
#define LN_ANA_TX_DRV_IDRV_IUP_CTRL_MASK GENMASK(4, 2)
#define LN_ANA_TX_DRV_ACCDRV_EN_MASK BIT(0)
/* LANE_REG(0307) */
#define LN_ANA_TX_DRV_ACCDRV_POL_SEL_MASK BIT(6)
#define LN_ANA_TX_DRV_ACCDRV_CTRL_MASK GENMASK(5, 3)
/* LANE_REG(030a) */
#define LN_ANA_TX_JEQ_EN_MASK  BIT(4)
#define LN_TX_JEQ_EVEN_CTRL_RBR_MASK GENMASK(3, 0)
/* LANE_REG(030b) */
#define LN_TX_JEQ_EVEN_CTRL_HBR_MASK GENMASK(7, 4)
#define LN_TX_JEQ_EVEN_CTRL_HBR2_MASK GENMASK(3, 0)
/* LANE_REG(030c) */
#define LN_TX_JEQ_ODD_CTRL_RBR_MASK GENMASK(3, 0)
/* LANE_REG(030d) */
#define LN_TX_JEQ_ODD_CTRL_HBR_MASK GENMASK(7, 4)
#define LN_TX_JEQ_ODD_CTRL_HBR2_MASK GENMASK(3, 0)
/* LANE_REG(0310) */
#define LN_ANA_TX_SYNC_LOSS_DET_MODE_MASK GENMASK(1, 0)
/* LANE_REG(0311) */
#define LN_TX_SER_40BIT_EN_RBR_MASK BIT(3)
#define LN_TX_SER_40BIT_EN_HBR_MASK BIT(2)
#define LN_TX_SER_40BIT_EN_HBR2_MASK BIT(1)
/* LANE_REG(0312) */
#define LN0_TX_SER_RATE_SEL_RBR_MASK BIT(5)
#define LN0_TX_SER_RATE_SEL_HBR_MASK BIT(4)
#define LN0_TX_SER_RATE_SEL_HBR2_MASK BIT(3)
#define LN0_TX_SER_RATE_SEL_HBR3_MASK BIT(2)
/* LANE_REG(0316) */
#define LN_ANA_TX_SER_VREG_GAIN_CTRL_MASK GENMASK(3, 0)
/* LANE_REG(031B) */
#define LN_ANA_TX_RESERVED_MASK  GENMASK(7, 0)
/* LANE_REG(031e) */
#define LN_POLARITY_INV_MASK  BIT(2)
#define LN_LANE_MODE_MASK  BIT(1)

/* LANE_REG(0412) */
#define LN1_TX_SER_RATE_SEL_RBR_MASK BIT(5)
#define LN1_TX_SER_RATE_SEL_HBR_MASK BIT(4)
#define LN1_TX_SER_RATE_SEL_HBR2_MASK BIT(3)
#define LN1_TX_SER_RATE_SEL_HBR3_MASK BIT(2)

/* LANE_REG(0512) */
#define LN2_TX_SER_RATE_SEL_RBR_MASK BIT(5)
#define LN2_TX_SER_RATE_SEL_HBR_MASK BIT(4)
#define LN2_TX_SER_RATE_SEL_HBR2_MASK BIT(3)
#define LN2_TX_SER_RATE_SEL_HBR3_MASK BIT(2)

/* LANE_REG(0612) */
#define LN3_TX_SER_RATE_SEL_RBR_MASK BIT(5)
#define LN3_TX_SER_RATE_SEL_HBR_MASK BIT(4)
#define LN3_TX_SER_RATE_SEL_HBR2_MASK BIT(3)
#define LN3_TX_SER_RATE_SEL_HBR3_MASK BIT(2)

#define HDMI14_MAX_RATE   340000000
#define HDMI20_MAX_RATE   600000000
#define FRL_3G3L_RATE   900000000
#define FRL_6G3L_RATE   1800000000
#define FRL_8G4L_RATE   3200000000

enum rk_hdptx_dp_link_rate{
	DP_BW_RBR,
	DP_BW_HBR,
	DP_BW_HBR2,
};

typedef struct rk_hdptx_reg_sequence{
	uint32_t reg;
	uint32_t value;
}rk_hdptx_reg_sequence;

#define REG_SEQ0(_reg,_value) { .reg=(_reg), .value=(_value) }

struct lcpll_config{
	uint64_t rate;
	uint8_t lcvco_mode_en;
	uint8_t pi_en;
	uint8_t clk_en_100m;
	uint8_t pms_mdiv;
	uint8_t pms_mdiv_afc;
	uint8_t pms_pdiv;
	uint8_t pms_refdiv;
	uint8_t pms_sdiv;
	uint8_t sdm_deno;
	uint8_t sdm_num_sign;
	uint8_t sdm_num;
	uint8_t sdc_n;
};

struct ropll_config{
	uint64_t rate;
	uint8_t pms_mdiv;
	uint8_t pms_mdiv_afc;
	uint8_t pms_pdiv;
	uint8_t pms_refdiv;
	uint8_t pms_sdiv;
	uint8_t sdm_en;
	uint8_t sdm_deno;
	uint8_t sdm_num_sign;
	uint8_t sdm_num;
	uint8_t sdc_n;
	uint8_t sdc_num;
	uint8_t sdc_deno;
};

struct tx_drv_ctrl{
	uint8_t tx_drv_lvl_ctrl;
	uint8_t tx_drv_post_lvl_ctrl;
	uint8_t ana_tx_drv_idrv_idn_ctrl;
	uint8_t ana_tx_drv_idrv_iup_ctrl;
	uint8_t ana_tx_drv_accdrv_en;
	uint8_t ana_tx_drv_accdrv_ctrl;
	uint8_t tx_drv_pre_lvl_ctrl;
	uint8_t ana_tx_jeq_en;
	uint8_t tx_jeq_even_ctrl;
	uint8_t tx_jeq_odd_ctrl;
};

enum rk_hdptx_reset{
	RST_APB,
	RST_INIT,
	RST_CMN,
	RST_LANE,
	RST_MAX,
};

typedef struct rk_hdptx_phy_cfg{
	unsigned num_phys;
	uint64_t phy_ids[2];
}rk_hdptx_phy_cfg;

typedef struct rk_hdptx_hdmi_cfg{
	unsigned mode;
	uint64_t rate;
	unsigned bpc;
}rk_hdptx_hdmi_cfg;

typedef struct rk_hdptx_phy{
	device*dev;
	const rk_hdptx_phy_cfg*cfg;
	regmap*regmap;
	regmap*grf;
	int phy_id;
	phy lane;
	phy*phys[1];
	phy_provider phy_provider;
	rk_hdptx_hdmi_cfg hdmi_cfg;
	phy_configure_opts_dp dp_cfg;
	clk*clks[2];
	reset_control*resets[RST_MAX];
	char clock_name[32];
	clk_hw clock_hw;
	clk_hw*clock_parent[1];
	clk_hw*clock_hws[1];
	clk_provider clock_provider;
	mutex lock;
	unsigned usage_count;
	unsigned link_rate;
	unsigned lanes;
	bool clocks_on;
	bool restrict_rate_change;
	bool phy_provider_registered;
	bool clock_hw_registered;
	bool clock_provider_registered;
}rk_hdptx_phy;

extern int rk_hdptx_poll(rk_hdptx_phy*hdptx,uint32_t reg,uint32_t mask,uint32_t expected,unsigned interval_us,unsigned timeout_us,uint32_t*last);
extern void rk_hdptx_phy_disable(rk_hdptx_phy*hdptx);
extern bool rk_hdptx_phy_clk_pll_calc(unsigned long long rate,struct ropll_config*cfg);
extern int rk_hdptx_pll_cmn_config(rk_hdptx_phy*hdptx);
extern int rk_hdptx_frl_lcpll_mode_config(rk_hdptx_phy*hdptx);
extern int rk_hdptx_tmds_ropll_mode_config(rk_hdptx_phy*hdptx);
extern int rk_hdptx_enable_clocks(rk_hdptx_phy*hdptx);
extern void rk_hdptx_disable_clocks(rk_hdptx_phy*hdptx);
extern int rk_hdptx_phy_consumer_get(rk_hdptx_phy*hdptx);
extern int rk_hdptx_phy_consumer_put(rk_hdptx_phy*hdptx,bool force);
extern int rk_hdptx_phy_set_rate(rk_hdptx_phy*hdptx,phy_configure_opts_dp*dp);
extern int rk_hdptx_phy_set_lanes(rk_hdptx_phy*hdptx,phy_configure_opts_dp*dp);
extern int rk_hdptx_phy_set_voltages(rk_hdptx_phy*hdptx,phy_configure_opts_dp*dp);
extern int rk_hdptx_phy_power_on(phy*lane);
extern void rk_hdptx_phy_power_off(phy*lane);
extern int rk_hdptx_phy_verify_hdmi_config(rk_hdptx_phy*hdptx,phy_configure_opts_hdmi*hdmi_in,rk_hdptx_hdmi_cfg*hdmi_out);
extern const phy_ops rk_hdptx_phy_ops;

#endif

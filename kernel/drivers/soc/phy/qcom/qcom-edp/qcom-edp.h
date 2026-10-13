/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_EDP_QCOM_EDP_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_EDP_QCOM_EDP_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<limits.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>

#define EDP_MAX_CLOCKS                         3U
#define EDP_SUPPLY_COUNT                       2U
#define EDP_AUX_CFG_COUNT                      13U

#define DP_PHY_CFG                             0x0010
#define DP_PHY_CFG_1                           0x0014
#define DP_PHY_PD_CTL                          0x001c
#define DP_PHY_MODE                            0x0020
#define DP_PHY_AUX_CFG(n)                      (0x0024U+4U*(n))
#define DP_PHY_AUX_INTERRUPT_MASK              0x0058
#define DP_PHY_VCO_DIV                         0x0074
#define DP_PHY_TX0_TX1_LANE_CTL                0x007c
#define DP_PHY_TX2_TX3_LANE_CTL                0x00a0
#define DP_PHY_STATUS                          0x00e0

#define TXN_CLKBUF_ENABLE                      0x0000
#define TXN_TX_EMP_POST1_LVL                   0x0004
#define TXN_TX_DRV_LVL                         0x0014
#define TXN_TX_DRV_LVL_OFFSET                  0x0018
#define TXN_RESET_TSYNC_EN                     0x001c
#define TXN_TX_BAND                            0x0028
#define TXN_RES_CODE_LANE_OFFSET_TX0           0x0044
#define TXN_RES_CODE_LANE_OFFSET_TX1           0x0048
#define TXN_TRANSCEIVER_BIAS_EN                0x0054
#define TXN_HIGHZ_DRVR_EN                      0x0058
#define TXN_TX_POL_INV                         0x005c
#define TXN_LANE_MODE_1                        0x0064
#define TXN_TRAN_DRVR_EMP_EN                   0x0078
#define TXN_LDO_CONFIG                         0x0084

#define DP_PHY_PD_CTL_PWRDN                    0x001U
#define DP_PHY_PD_CTL_PSR_PWRDN                0x002U
#define DP_PHY_PD_CTL_AUX_PWRDN                0x004U
#define DP_PHY_PD_CTL_LANE_0_1_PWRDN           0x008U
#define DP_PHY_PD_CTL_LANE_2_3_PWRDN           0x010U
#define DP_PHY_PD_CTL_PLL_PWRDN                0x020U
#define DP_PHY_PD_CTL_DP_CLAMP_EN              0x040U

#define PHY_AUX_STOP_ERR_MASK                  0x01U
#define PHY_AUX_DEC_ERR_MASK                   0x02U
#define PHY_AUX_SYNC_ERR_MASK                  0x04U
#define PHY_AUX_ALIGN_ERR_MASK                 0x08U
#define PHY_AUX_REQ_ERR_MASK                   0x10U

typedef struct edp_region{
	uint8_t*base;
	size_t length;
}edp_region;

typedef struct qcom_edp_swing_cfg{
	const uint8_t(*swing_low)[4];
	const uint8_t(*swing_high)[4];
	const uint8_t(*pre_low)[4];
	const uint8_t(*pre_high)[4];
}qcom_edp_swing_cfg;

typedef struct qcom_edp_pll_regs{
	uint16_t hsclk_sel;
	uint16_t code1;
	uint16_t code2;
	uint16_t ssc_step1;
	uint16_t ssc_step2;
	uint16_t cp_ctrl;
	uint16_t pll_rctrl;
	uint16_t pll_cctrl;
	uint16_t core_div;
	uint16_t lock1;
	uint16_t lock2;
	uint16_t dec_start;
	uint16_t frac1;
	uint16_t frac2;
	uint16_t frac3;
	uint16_t integ0;
	uint16_t integ1;
	uint16_t tune1;
	uint16_t tune2;
	uint16_t bg_timer;
	uint16_t ssc_center;
	uint16_t ssc_adj1;
	uint16_t ssc_per1;
	uint16_t ssc_per2;
	uint16_t bias;
	uint16_t clk_enable;
	uint16_t sys_clk_ctrl;
	uint16_t sysclk_buf;
	uint16_t pll_ivco;
	uint16_t sysclk_en;
	uint16_t reset_sm;
	uint16_t lock_cmp_en;
	uint16_t vco_tune_ctrl;
	uint16_t vco_tune_map;
	uint16_t clk_select;
	uint16_t core_clk_en;
	uint16_t cmn_config;
	uint16_t svs_clk_sel;
	uint16_t clk_fwd;
	uint16_t cmn_status;
	uint16_t ready_status;
}qcom_edp_pll_regs;

typedef struct qcom_edp_pll_rate{
	uint16_t link_rate;
	uint8_t hsclk_sel;
	uint8_t dec_start;
	uint8_t frac2;
	uint8_t frac3;
	uint8_t lock1;
	uint8_t lock2;
	uint8_t code1;
	uint8_t code2;
}qcom_edp_pll_rate;

typedef enum qcom_edp_generation{
	QCOM_EDP_V4,
	QCOM_EDP_V6,
	QCOM_EDP_V8,
}qcom_edp_generation;

typedef enum qcom_edp_ldo_kind{
	QCOM_EDP_LDO_V3,
	QCOM_EDP_LDO_V4,
	QCOM_EDP_LDO_V6,
}qcom_edp_ldo_kind;

typedef struct qcom_edp_cfg{
	const qcom_edp_pll_regs*regs;
	const qcom_edp_pll_rate*rates;
	const qcom_edp_swing_cfg*dp_swing;
	const qcom_edp_swing_cfg*edp_swing;
	const uint8_t*aux_cfg;
	const uint8_t*vco_div;
	qcom_edp_generation generation;
	qcom_edp_ldo_kind ldo;
	bool default_edp;
}qcom_edp_cfg;

typedef struct qcom_edp{
	device*dev;
	const qcom_edp_cfg*cfg;
	edp_region edp;
	edp_region tx0;
	edp_region tx1;
	edp_region pll;
	clk*clocks[EDP_MAX_CLOCKS];
	unsigned clock_count;
	regulator*supplies[EDP_SUPPLY_COUNT];
	phy_configure_opts_dp opts;
	phy lane;
	phy*lanes[1];
	phy_provider phy_provider;
	clk_hw link_hw;
	clk_hw pixel_hw;
	clk_hw*clock_hws[2];
	clk_provider clock_provider;
	char clock_names[2][96];
	mutex lock;
	bool is_edp;
	bool initialized;
	bool powered;
	bool phy_registered;
	bool clock_provider_registered;
	unsigned clock_hw_registered;
}qcom_edp;

extern const qcom_edp_cfg qcom_edp_glymur_cfg;
extern const qcom_edp_cfg qcom_edp_sa8775p_cfg;
extern const qcom_edp_cfg qcom_edp_sc7280_cfg;
extern const qcom_edp_cfg qcom_edp_sc8180x_cfg;
extern const qcom_edp_cfg qcom_edp_sc8280xp_dp_cfg;
extern const qcom_edp_cfg qcom_edp_sc8280xp_edp_cfg;
extern const qcom_edp_cfg qcom_edp_x1e80100_cfg;
extern const phy_ops edp_phy_ops;

extern bool edp_region_valid(const edp_region*region,unsigned offset);
extern void edp_write(const edp_region*region,unsigned offset,uint32_t value);
extern uint32_t edp_read(const edp_region*region,unsigned offset);
extern int edp_map_resources(qcom_edp*edp);
extern void edp_put_resources(qcom_edp*edp);
extern int edp_get_resources(qcom_edp*edp);
extern int edp_register_clocks(qcom_edp*edp);
extern int edp_unregister_clocks(qcom_edp*edp);

#endif

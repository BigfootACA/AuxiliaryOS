/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_COMBO_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_COMBO_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<kernel/usb/typec.h>
#include<platform.h>

#include"../headers/phy-qcom-qmp.h"
#include"../headers/phy-qcom-qmp-pcs-aon-v6.h"
#include"../headers/phy-qcom-qmp-pcs-aon-v8.h"
#include"../headers/phy-qcom-qmp-pcs-misc-v3.h"
#include"../headers/phy-qcom-qmp-pcs-misc-v4.h"
#include"../headers/phy-qcom-qmp-pcs-misc-v5.h"
#include"../headers/phy-qcom-qmp-pcs-misc-v8.h"
#include"../headers/phy-qcom-qmp-pcs-usb-v4.h"
#include"../headers/phy-qcom-qmp-pcs-usb-v5.h"
#include"../headers/phy-qcom-qmp-pcs-usb-v6.h"
#include"../headers/phy-qcom-qmp-pcs-usb-v8.h"
#include"../headers/phy-qcom-qmp-dp-com-v3.h"
#include"../headers/phy-qcom-qmp-dp-phy.h"
#include"../headers/phy-qcom-qmp-dp-phy-v3.h"
#include"../headers/phy-qcom-qmp-dp-phy-v4.h"
#include"../headers/phy-qcom-qmp-dp-phy-v5.h"
#include"../headers/phy-qcom-qmp-dp-phy-v6.h"
#include"../headers/phy-qcom-qmp-dp-phy-v8.h"
#include"../headers/phy-qcom-qmp-usb43-pcs-v8.h"

#define QMP_COMBO_USB3_PHY        0U
#define QMP_COMBO_DP_PHY          1U
#define QMP_COMBO_PIPE_CLK        0U
#define QMP_COMBO_DP_LINK_CLK     1U
#define QMP_COMBO_DP_VCO_DIV_CLK  2U
#define QMP_COMBO_MAX_CLOCKS      4U
#define QMP_COMBO_MAX_RESETS      2U
#define QMP_COMBO_MAX_VREGS       3U
#define QMP_COMBO_POLL_US         500U
#define QMP_COMBO_TIMEOUT_US      10000U
#define SW_DPPHY_RESET             BIT(0)
#define SW_DPPHY_RESET_MUX         BIT(1)
#define SW_USB3PHY_RESET           BIT(2)
#define SW_USB3PHY_RESET_MUX       BIT(3)
#define USB3_MODE                  BIT(0)
#define DP_MODE                    BIT(1)
#define SW_PORTSELECT_VAL          BIT(0)
#define SW_PORTSELECT_MUX          BIT(1)
#define INVERT_CC_POLARITY         BIT(2)

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

enum qmpphy_mode{
	QMPPHY_MODE_USB3DP=0,
	QMPPHY_MODE_DP_ONLY,
	QMPPHY_MODE_USB3_ONLY,
};

enum qphy_reg_layout{
	QPHY_SW_RESET,
	QPHY_START_CTRL,
	QPHY_PCS_STATUS,
	QPHY_PCS_AUTONOMOUS_MODE_CTRL,
	QPHY_PCS_LFPS_RXTERM_IRQ_CLEAR,
	QPHY_PCS_POWER_DOWN_CONTROL,
	QPHY_PCS_CLAMP_ENABLE,
	QPHY_COM_RESETSM_CNTRL,
	QPHY_COM_C_READY_STATUS,
	QPHY_COM_CMN_STATUS,
	QPHY_COM_BIAS_EN_CLKBUFLR_EN,
	QPHY_DP_PHY_STATUS,
	QPHY_DP_PHY_VCO_DIV,
	QPHY_TX_TX_POL_INV,
	QPHY_TX_TX_DRV_LVL,
	QPHY_TX_TX_EMP_POST1_LVL,
	QPHY_TX_HIGHZ_DRVR_EN,
	QPHY_TX_TRANSCEIVER_BIAS_EN,
	QPHY_AON_TOGGLE_ENABLE,
	QPHY_DP_AON_TOGGLE_ENABLE,
	QPHY_LAYOUT_SIZE,
};

struct regulator_bulk_data{
	const char*supply;
	int init_load_uA;
};

struct qmp_phy_init_tbl{
	unsigned offset;
	unsigned val;
	const char*name;
	uint8_t lane_mask;
};

#define QMP_PHY_INIT_CFG(_offset,_value) { \
	.offset=(_offset), \
	.val=(_value), \
	.name=#_offset, \
	.lane_mask=0xff, \
}
#define QMP_PHY_INIT_CFG_LANE(_offset,_value,_lane) { \
	.offset=(_offset), \
	.val=(_value), \
	.name=#_offset, \
	.lane_mask=(_lane), \
}

struct qmp_combo;

struct qmp_combo_offsets{
	u16 com;
	u16 aon_toggle;
	u16 txa;
	u16 rxa;
	u16 txb;
	u16 rxb;
	u16 usb3_serdes;
	u16 usb3_pcs_misc;
	u16 usb3_pcs;
	u16 usb3_pcs_aon;
	u16 usb3_pcs_usb;
	u16 dp_serdes;
	u16 dp_txa;
	u16 dp_txb;
	u16 dp_dp_phy;
};

struct qmp_phy_cfg{
	const struct qmp_combo_offsets*offsets;
	const struct qmp_phy_init_tbl*serdes_tbl;
	int serdes_tbl_num;
	const struct qmp_phy_init_tbl*tx_tbl;
	int tx_tbl_num;
	const struct qmp_phy_init_tbl*rx_tbl;
	int rx_tbl_num;
	const struct qmp_phy_init_tbl*pcs_tbl;
	int pcs_tbl_num;
	const struct qmp_phy_init_tbl*pcs_usb_tbl;
	int pcs_usb_tbl_num;
	const struct qmp_phy_init_tbl*pcs_misc_tbl;
	int pcs_misc_tbl_num;
	const struct qmp_phy_init_tbl*dp_serdes_tbl;
	int dp_serdes_tbl_num;
	const struct qmp_phy_init_tbl*dp_tx_tbl;
	int dp_tx_tbl_num;
	const struct qmp_phy_init_tbl*serdes_tbl_rbr;
	int serdes_tbl_rbr_num;
	const struct qmp_phy_init_tbl*serdes_tbl_hbr;
	int serdes_tbl_hbr_num;
	const struct qmp_phy_init_tbl*serdes_tbl_hbr2;
	int serdes_tbl_hbr2_num;
	const struct qmp_phy_init_tbl*serdes_tbl_hbr3;
	int serdes_tbl_hbr3_num;
	const u8(*swing_hbr_rbr)[4][4];
	const u8(*swing_hbr3_hbr2)[4][4];
	const u8(*pre_emphasis_hbr_rbr)[4][4];
	const u8(*pre_emphasis_hbr3_hbr2)[4][4];
	int(*configure_dp_clocks)(struct qmp_combo*qmp);
	int(*configure_dp_phy)(struct qmp_combo*qmp);
	void(*configure_dp_tx)(struct qmp_combo*qmp);
	int(*calibrate_dp_phy)(struct qmp_combo*qmp);
	void(*dp_aux_init)(struct qmp_combo*qmp);
	const char*const*reset_list;
	int num_resets;
	const struct regulator_bulk_data*vreg_list;
	int num_vregs;
	const unsigned int*regs;
	bool has_pwrdn_delay;
	unsigned int pcs_usb_offset;
	bool invert_cc_polarity;
};

typedef struct qmp_combo_match{
	const struct qmp_phy_cfg*cfg;
	bool downstream;
}qmp_combo_match;

typedef struct qmp_region{
	uint8_t*base;
	size_t length;
}qmp_region;

struct qmp_combo{
	device*dev;
	const struct qmp_phy_cfg*cfg;
	qmp_region com;
	qmp_region aon_toggle;
	qmp_region serdes;
	qmp_region tx;
	qmp_region rx;
	qmp_region tx2;
	qmp_region rx2;
	qmp_region pcs;
	qmp_region pcs_misc;
	qmp_region pcs_aon;
	qmp_region pcs_usb;
	qmp_region dp_serdes;
	qmp_region dp_tx;
	qmp_region dp_tx2;
	qmp_region dp_phy;
	clk*clks[QMP_COMBO_MAX_CLOCKS];
	clk*pipe_clk;
	clk*ref_clk_src;
	reset_control*resets[QMP_COMBO_MAX_RESETS];
	regulator*vregs[QMP_COMBO_MAX_VREGS];
	unsigned num_resets;
	unsigned num_vregs;
	mutex lock;
	unsigned common_users;
	enum qmpphy_mode qmpphy_mode;
	unsigned int dp_lane_limit;
	bool reverse;
	phy_mode usb_mode;
	phy_configure_opts_dp dp_opts;
	unsigned dp_aux_cfg;
	bool usb_initialized;
	bool usb_powered;
	bool dp_powered;
	clk_fixed_rate pipe_fixed;
	clk_hw*pipe_hw;
	clk_hw dp_link_hw;
	clk_hw dp_pixel_hw;
	clk_hw*clock_hws[3];
	clk_hw*legacy_usb_clock_hws[1];
	clk_hw*legacy_dp_clock_hws[2];
	clk_provider clock_providers[2];
	unsigned clock_provider_count;
	unsigned clock_hw_count;
	char clock_names[3][96];
	phy usb_lane;
	phy dp_lane;
	phy*phys[2];
	phy_provider phy_provider;
	typec_switch_dev*typec_sw;
	typec_orientation requested_orientation;
	enum qmpphy_mode requested_mode;
	unsigned applied_generation;
	unsigned staged_generation;
	unsigned staged_old_limit;
	enum qmpphy_mode staged_old_mode;
	bool staged_old_reverse;
	bool staged_old_hw_portselect;
	bool config_staged;
	bool orientation_pending;
	bool detach_pending;
	bool typec_connected;
	wait_queue config_wait;
	typec_mux_dev*typec_mux;
	of_node usb_node;
	of_node dp_node;
	device legacy_clock_consumer;
	bool legacy;
	bool downstream;
	bool static_orientation;
	bool hw_portselect;
	bool hw_portselect_active;
};

extern int qmp_read(const qmp_region*region,unsigned offset,uint32_t*value);
extern int qmp_write(const qmp_region*region,unsigned offset,uint32_t value);
extern int qmp_update(const qmp_region*region,unsigned offset,uint32_t mask,uint32_t value);
extern int qmp_poll_set(const qmp_region*region,unsigned offset,uint32_t mask);
extern int qmp_poll_clear(const qmp_region*region,unsigned offset,uint32_t mask);
extern int qmp_write_table(const qmp_region*region,const struct qmp_phy_init_tbl*table,unsigned count,uint8_t lane_mask);
extern int qmp_combo_validate(struct qmp_combo*qmp);
extern const qmp_region*qmp_combo_aon_toggle_region(const struct qmp_combo*qmp);
extern const struct qmp_phy_cfg*qmp_combo_downstream_tree_cfg(fdt tree,const struct qmp_phy_cfg*fallback);
extern const struct qmp_phy_cfg*qmp_combo_downstream_cfg(device*dev,const struct qmp_phy_cfg*fallback);
extern int qmp_combo_dp_serdes_init(struct qmp_combo*qmp);
extern bool qmp_combo_configure_dp_mode(struct qmp_combo*qmp);
extern void qmp_v3_dp_aux_init(struct qmp_combo*qmp);
extern void qmp_v3_configure_dp_tx(struct qmp_combo*qmp);
extern int qmp_v3_configure_dp_clocks(struct qmp_combo*qmp);
extern int qmp_v3_configure_dp_phy(struct qmp_combo*qmp);
extern int qmp_v3_calibrate_dp_phy(struct qmp_combo*qmp);
extern void qmp_v4_dp_aux_init(struct qmp_combo*qmp);
extern void qmp_v4_configure_dp_tx(struct qmp_combo*qmp);
extern int qmp_v4_configure_dp_phy(struct qmp_combo*qmp);
extern int qmp_v4_calibrate_dp_phy(struct qmp_combo*qmp);
extern void qmp_v8_dp_aux_init(struct qmp_combo*qmp);
extern int qmp_v8_configure_dp_clocks(struct qmp_combo*qmp);
extern int qmp_v8_configure_dp_phy(struct qmp_combo*qmp);
extern int qmp_combo_reconfigure_locked(struct qmp_combo*qmp,bool reverse,enum qmpphy_mode mode);
extern int qmp_combo_get_resources(struct qmp_combo*qmp);
extern void qmp_combo_put_resources(struct qmp_combo*qmp);
extern int qmp_combo_typec_switch_set(typec_switch_dev*sw,typec_orientation orientation);
extern int qmp_combo_typec_switch_set_port(typec_switch_dev*sw,bool connected,typec_orientation orientation);
extern int qmp_combo_typec_set_mode(struct qmp_combo*qmp,enum qmpphy_mode mode);
extern int qmp_combo_apply_usb_config(phy*lane,unsigned*generation,bool*retrain);
extern int qmp_combo_finish_usb_config(phy*lane,bool commit);
extern int qmp_combo_usb_init(phy*lane);
extern void qmp_combo_usb_exit(phy*lane);
extern int qmp_combo_usb_power_on(phy*lane);
extern void qmp_combo_usb_power_off(phy*lane);
extern int qmp_combo_usb_set_mode(phy*lane,phy_mode mode,unsigned submode);
extern int qmp_combo_dp_init(phy*lane);
extern void qmp_combo_dp_exit(phy*lane);
extern int qmp_combo_dp_power_on(phy*lane);
extern void qmp_combo_dp_power_off(phy*lane);
extern int qmp_combo_dp_configure(phy*lane,const void*options);
extern const phy_ops qmp_combo_usb_phy_ops;
extern const phy_ops qmp_combo_dp_phy_ops;
extern int qmp_combo_probe(device*dev);
extern int qmp_combo_remove(device*dev);
extern int qmp_combo_select_match(device*dev,struct qmp_combo*qmp);

#endif

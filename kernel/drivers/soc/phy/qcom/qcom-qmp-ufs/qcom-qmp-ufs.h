/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_UFS_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_UFS_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<platform.h>

#include"../headers/phy-qcom-qmp.h"
#include"../headers/phy-qcom-qmp-pcs-ufs-v2.h"
#include"../headers/phy-qcom-qmp-pcs-ufs-v3.h"
#include"../headers/phy-qcom-qmp-pcs-ufs-v4.h"
#include"../headers/phy-qcom-qmp-pcs-ufs-v5.h"
#include"../headers/phy-qcom-qmp-pcs-ufs-v6.h"
#include"../headers/phy-qcom-qmp-pcs-ufs-v7.h"
#include"../headers/phy-qcom-qmp-qserdes-txrx-ufs-v6.h"
#include"../headers/phy-qcom-qmp-qserdes-txrx-ufs-v7.h"
#include"../headers/phy-qcom-qmp-qserdes-txrx-ufs-v8.h"

#define PCS_READY                       BIT(0)
#define QMP_UFS_INIT_TIMEOUT_US         10000U
#define QMP_UFS_POLL_US                 200U
#define QMP_UFS_MAX_CLOCKS              16U
#define QMP_UFS_MAX_VREGS               5U
#define QMP_UFS_SYMBOL_CLOCKS           3U
#define QMP_UFS_V3_DOWNSTREAM_LENGTH    0xddcU
#define NUM_OVERLAY                     2
#define UFS_HS_G2                       2U
#define UFS_HS_G3                       3U
#define UFS_HS_G4                       4U
#define UFS_HS_G5                       5U
#define QMP_UFS_RX_LINECFG_DISABLE      BIT(1)

typedef uint16_t u16;

enum qphy_reg_layout{
	QPHY_SW_RESET,
	QPHY_START_CTRL,
	QPHY_PCS_READY_STATUS,
	QPHY_PCS_POWER_DOWN_CONTROL,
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

struct qmp_ufs_offsets{
	u16 serdes;
	u16 pcs;
	u16 tx;
	u16 rx;
	u16 tx2;
	u16 rx2;
};

struct qmp_phy_cfg_tbls{
	const struct qmp_phy_init_tbl*serdes;
	int serdes_num;
	const struct qmp_phy_init_tbl*tx;
	int tx_num;
	const struct qmp_phy_init_tbl*rx;
	int rx_num;
	const struct qmp_phy_init_tbl*pcs;
	int pcs_num;
	uint32_t max_gear;
};

struct qmp_phy_cfg{
	int lanes;
	const struct qmp_ufs_offsets*offsets;
	uint32_t max_supported_gear;
	size_t min_resource_size;
	const struct qmp_phy_cfg_tbls tbls;
	const struct qmp_phy_cfg_tbls tbls_hs_b;
	const struct qmp_phy_cfg_tbls tbls_hs_overlay[NUM_OVERLAY];
	const struct regulator_bulk_data*vreg_list;
	int num_vregs;
	const unsigned*regs;
	unsigned rx_linecfg_disable;
	bool no_pcs_sw_reset;
	bool has_rx_linecfg;
	bool unsupported;
};

typedef struct qmp_ufs_block{
	uint8_t*base;
	size_t length;
}qmp_ufs_block;

typedef struct qcom_qmp_ufs{
	device*dev;
	const struct qmp_phy_cfg*cfg;
	qmp_ufs_block serdes;
	qmp_ufs_block pcs;
	qmp_ufs_block tx;
	qmp_ufs_block rx;
	qmp_ufs_block tx2;
	qmp_ufs_block rx2;
	clk*clks[QMP_UFS_MAX_CLOCKS];
	regulator*vregs[QMP_UFS_MAX_VREGS];
	unsigned num_clks;
	unsigned num_vregs;
	reset_control*ufs_reset;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	of_node provider_node;
	clk_fixed_rate symbol_fixed[QMP_UFS_SYMBOL_CLOCKS];
	clk_hw*symbol_hws[QMP_UFS_SYMBOL_CLOCKS];
	clk_provider symbol_provider;
	char symbol_names[QMP_UFS_SYMBOL_CLOCKS][96];
	phy_mode mode;
	unsigned gear;
	bool legacy;
	bool clocks_enabled;
	bool regulators_enabled;
	bool domain_enabled;
	bool powered;
	bool phy_registered;
	bool symbol_provider_registered;
	unsigned symbol_registered;
}qcom_qmp_ufs;

extern bool qmp_ufs_range_valid(const qmp_ufs_block*block,unsigned offset);
extern int qmp_ufs_phy_configure(phy*lane,const void*options);
extern void qmp_ufs_phy_exit(phy*lane);
extern void qmp_ufs_phy_power_off(phy*lane);
extern int qmp_ufs_find_provider_node(qcom_qmp_ufs*qmp);
extern int qmp_ufs_parse_resources(qcom_qmp_ufs*qmp);
extern bool qmp_ufs_clock_optional(const char*name);
extern int qmp_ufs_get_resources(qcom_qmp_ufs*qmp);
extern void qmp_ufs_put_resources(qcom_qmp_ufs*qmp);
extern int qmp_ufs_enable_regulators(qcom_qmp_ufs*qmp);
extern void qmp_ufs_disable_regulators(qcom_qmp_ufs*qmp);
extern const phy_ops qmp_ufs_phy_ops;
extern bool qmp_ufs_cfg_supported(const struct qmp_phy_cfg *cfg);

#endif

/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_PCIE_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_PCIE_H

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
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>

#include"../headers/phy-qcom-qmp.h"
#include"../headers/phy-qcom-qmp-pcs-misc-v3.h"
#include"../headers/phy-qcom-qmp-pcs-pcie-v4.h"
#include"../headers/phy-qcom-qmp-pcs-pcie-v4_20.h"
#include"../headers/phy-qcom-qmp-pcs-pcie-v5.h"
#include"../headers/phy-qcom-qmp-pcs-pcie-v5_20.h"
#include"../headers/phy-qcom-qmp-pcs-pcie-v6.h"
#include"../headers/phy-qcom-qmp-pcs-pcie-v6_20.h"
#include"../headers/phy-qcom-qmp-pcs-pcie-v6_30.h"
#include"../headers/phy-qcom-qmp-pcs-pcie-v8.h"
#include"../headers/phy-qcom-qmp-pcs-v6_30.h"
#include"../headers/phy-qcom-qmp-pcie-qhp.h"
#include"../headers/phy-qcom-qmp-qserdes-txrx-pcie-v8.h"

#define QMP_PCIE_TIMEOUT_US    10000U
#define QMP_PCIE_POLL_US       200U
#define QMP_PCIE_MAX_CLOCKS    6U
#define QMP_PCIE_MAX_PIPE_CLKS 2U
#define QMP_PCIE_MAX_RESETS    2U
#define QMP_PCIE_MAX_VREGS     3U
#define QMP_PCIE_PIPE_CLK      0U
#define QMP_PCIE_PHY_AUX_CLK   1U

typedef uint16_t u16;

enum qphy_reg_layout{
	QPHY_SW_RESET,
	QPHY_START_CTRL,
	QPHY_PCS_STATUS,
	QPHY_PCS_POWER_DOWN_CONTROL,
	QPHY_LAYOUT_SIZE,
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

struct qmp_pcie_offsets{
	u16 serdes;
	u16 pcs;
	u16 pcs_misc;
	u16 pcs_lane1;
	u16 tx;
	u16 rx;
	u16 tx2;
	u16 rx2;
	u16 txz;
	u16 rxz;
	u16 txrxz;
	u16 ln_shrd;
};

struct qmp_phy_cfg_tbls{
	const struct qmp_phy_init_tbl*serdes;
	int serdes_num;
	const struct qmp_phy_init_tbl*tx;
	int tx_num;
	const struct qmp_phy_init_tbl*rx;
	int rx_num;
	const struct qmp_phy_init_tbl*txz;
	int txz_num;
	const struct qmp_phy_init_tbl*rxz;
	int rxz_num;
	const struct qmp_phy_init_tbl*pcs;
	int pcs_num;
	const struct qmp_phy_init_tbl*pcs_misc;
	int pcs_misc_num;
	const struct qmp_phy_init_tbl*pcs_lane1;
	int pcs_lane1_num;
	const struct qmp_phy_init_tbl*ln_shrd;
	int ln_shrd_num;
};

struct qmp_phy_cfg{
	int lanes;
	const struct qmp_pcie_offsets*offsets;
	struct qmp_phy_cfg_tbls tbls;
	const struct qmp_phy_cfg_tbls*tbls_rc;
	const struct qmp_phy_cfg_tbls*tbls_ep;
	const struct qmp_phy_init_tbl*serdes_4ln_tbl;
	int serdes_4ln_num;
	const char*const*reset_list;
	int num_resets;
	const char*const*vreg_list;
	int num_vregs;
	const unsigned int*regs;
	unsigned int pwrdn_ctrl;
	unsigned int phy_status;
	bool skip_start_delay;
	unsigned long pipe_clock_rate;
	unsigned long aux_clock_rate;
};

typedef struct qmp_pcie_region{
	uint8_t*base;
	size_t length;
}qmp_pcie_region;

typedef struct qcom_qmp_pcie{
	device*dev;
	const struct qmp_phy_cfg*cfg;
	qmp_pcie_region serdes;
	qmp_pcie_region pcs;
	qmp_pcie_region pcs_misc;
	qmp_pcie_region pcs_lane1;
	qmp_pcie_region tx;
	qmp_pcie_region rx;
	qmp_pcie_region tx2;
	qmp_pcie_region rx2;
	qmp_pcie_region txz;
	qmp_pcie_region rxz;
	qmp_pcie_region ln_shrd;
	qmp_pcie_region port_b;
	clk*clks[QMP_PCIE_MAX_CLOCKS];
	clk*pipe_clks[QMP_PCIE_MAX_PIPE_CLKS];
	reset_control*resets[QMP_PCIE_MAX_RESETS];
	reset_control*nocsr_reset;
	regulator*vregs[QMP_PCIE_MAX_VREGS];
	unsigned num_resets;
	unsigned num_vregs;
	clk_fixed_rate pipe_fixed;
	clk_fixed_rate aux_fixed;
	clk_hw*clock_hws[2];
	clk_provider clock_provider;
	char clock_names[2][96];
	unsigned clock_hw_count;
	of_node provider_node;
	device legacy_clock_consumer;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	unsigned mode;
	unsigned num_lanes;
	regmap*tcsr_4ln_map;
	uint64_t tcsr_4ln_addr;
	uint32_t tcsr_4ln_offset;
	unsigned tcsr_4ln_bit;
	bool tcsr_4ln_config;
	bool skip_init;
	bool clock_provider_registered;
	bool initialized;
	bool powered;
	bool legacy;
}qcom_qmp_pcie;

extern bool qmp_pcie_region_valid(const qmp_pcie_region*region,unsigned offset);
extern int qmp_pcie_read(const qmp_pcie_region*region,unsigned offset,uint32_t*value);
extern int qmp_pcie_update(const qmp_pcie_region*region,unsigned offset,uint32_t mask,uint32_t value);
extern bool qmp_pcie_check_bits(const qmp_pcie_region*region,unsigned offset,uint32_t bits);
extern int qmp_pcie_write_table(const qmp_pcie_region*region,const struct qmp_phy_init_tbl*table,int count,uint8_t lane_mask);
extern int qmp_pcie_validate_table(const qmp_pcie_region*region,const struct qmp_phy_init_tbl*table,int count);
extern int qmp_pcie_subregion(const qmp_pcie_region*parent,size_t offset,qmp_pcie_region*region);
extern int qmp_pcie_find_legacy_child(qcom_qmp_pcie*qmp);
extern int qmp_pcie_parse_legacy(qcom_qmp_pcie*qmp);
extern int qmp_pcie_parse_modern(qcom_qmp_pcie*qmp);
extern int qmp_pcie_validate_tbls(qcom_qmp_pcie*qmp,const struct qmp_phy_cfg_tbls*tbls);
extern int qmp_pcie_validate_port_b(qcom_qmp_pcie*qmp,const struct qmp_phy_cfg_tbls*tbls);
extern int qmp_pcie_validate(qcom_qmp_pcie*qmp);
typedef int(*qmp_pcie_io_write_fn)(uint64_t address,uint32_t value);
extern int qmp_pcie_configure_4ln_io(qcom_qmp_pcie*qmp,unsigned lanes,qmp_pcie_io_write_fn write);
extern const phy_ops qmp_pcie_phy_ops;
extern int qmp_pcie_probe(device*dev);

#endif

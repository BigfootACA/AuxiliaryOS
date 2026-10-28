/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QUSB2_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QUSB2_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/power/regulator.h>
#include<kernel/storage/eeprom.h>

#include"qcom-qusb2-data.h"

typedef struct qusb2_override{
	uint8_t value;
	bool present;
}qusb2_override;

typedef struct qusb2_overrides{
	qusb2_override imp_res_offset;
	qusb2_override hstx_trim;
	qusb2_override preemphasis;
	qusb2_override preemphasis_width;
	qusb2_override bias_ctrl;
	qusb2_override charge_ctrl;
	qusb2_override hsdisc_trim;
}qusb2_overrides;

typedef struct qcom_qusb2_phy{
	device*dev;
	uint8_t*base;
	size_t length;
	const struct qusb2_phy_cfg*cfg;
	uint32_t regs[QUSB2PHY_INTR_CTRL+1];
	struct qusb2_phy_init_tbl*downstream_tbl;
	unsigned downstream_tbl_num;
	clk*cfg_ahb_clk;
	clk*ref_clk;
	clk*ref_clk_src;
	clk*iface_clk;
	reset_control*reset;
	regulator*vregs[3];
	regmap*tcsr;
	nvmem_cell*trim_cell;
	qusb2_overrides overrides;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	phy_mode mode;
	bool initialized;
	bool has_se_clk_scheme;
	bool downstream;
	bool ref_clk_enabled;
	bool ref_clk_src_enabled;
}qcom_qusb2_phy;

extern int qusb2_read_downstream_layout(qcom_qusb2_phy*qphy);
extern int qusb2_read_downstream_sequence(qcom_qusb2_phy*qphy);
extern int qusb2_validate_layout(qcom_qusb2_phy*qphy);
extern void qusb2_read_overrides(qcom_qusb2_phy*qphy);
extern int qusb2_get_trim_cell(qcom_qusb2_phy*qphy);
extern int qusb2_apply_trim(qcom_qusb2_phy*qphy);
extern int qcom_qusb2_init(phy*lane);
extern void qcom_qusb2_exit(phy*lane);

#endif

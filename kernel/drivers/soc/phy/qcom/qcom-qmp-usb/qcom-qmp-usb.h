/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_USB_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_USB_H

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
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<platform.h>

#include"../headers/phy-qcom-qmp.h"
#include"../headers/phy-qcom-qmp-pcs-misc-v3.h"
#include"../headers/phy-qcom-qmp-pcs-misc-v4.h"
#include"../headers/phy-qcom-qmp-pcs-usb-v4.h"
#include"../headers/phy-qcom-qmp-pcs-usb-v5.h"
#include"../headers/phy-qcom-qmp-pcs-usb-v6.h"
#include"../headers/phy-qcom-qmp-pcs-usb-v7.h"
#include"../headers/phy-qcom-qmp-pcs-usb-v8.h"

#define QMP_USB_PHY_INIT_TIMEOUT_US 10000U
#define QMP_USB_PHY_POLL_US         200U
#define QMP_USB_MAX_CLOCKS          4U
#define QMP_USB_MAX_RESETS          2U
#define QMP_USB_MAX_VREGS           3U

typedef uint16_t u16;

enum qphy_reg_layout{
	QPHY_SW_RESET,
	QPHY_START_CTRL,
	QPHY_PCS_STATUS,
	QPHY_PCS_AUTONOMOUS_MODE_CTRL,
	QPHY_PCS_LFPS_RXTERM_IRQ_CLEAR,
	QPHY_PCS_POWER_DOWN_CONTROL,
	QPHY_PCS_MISC_CLAMP_ENABLE,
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

struct qmp_usb_offsets{
	u16 serdes;
	u16 pcs;
	u16 pcs_misc;
	u16 pcs_usb;
	u16 tx;
	u16 rx;
};

struct qmp_phy_cfg{
	const struct qmp_usb_offsets*offsets;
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
	const struct regulator_bulk_data*vreg_list;
	int num_vregs;
	const unsigned int*regs;
	bool has_pwrdn_delay;
	unsigned int pcs_usb_offset;
};

typedef struct qcom_qmp_usb{
	device*dev;
	const struct qmp_phy_cfg*cfg;
	uint8_t*serdes;
	uint8_t*tx;
	uint8_t*rx;
	uint8_t*pcs;
	uint8_t*pcs_usb;
	uint8_t*pcs_misc;
	size_t serdes_length;
	size_t tx_length;
	size_t rx_length;
	size_t pcs_length;
	size_t pcs_usb_length;
	size_t pcs_misc_length;
	clk*clks[QMP_USB_MAX_CLOCKS];
	clk*pipe_clk;
	reset_control*resets[QMP_USB_MAX_RESETS];
	regulator*vregs[QMP_USB_MAX_VREGS];
	unsigned num_resets;
	unsigned num_vregs;
	clk_fixed_rate pipe_clk_fixed;
	clk_hw*pipe_clk_hw;
	clk_hw*pipe_clk_hws[1];
	clk_provider pipe_clk_provider;
	char*pipe_clk_name;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	of_node provider_node;
	device legacy_clock_consumer;
	phy_mode mode;
	bool pipe_clk_hw_registered;
	bool pipe_clk_provider_registered;
	bool initialized;
	bool powered;
	bool legacy;
	bool downstream;
}qcom_qmp_usb;

extern int qmp_usb_validate_layout(qcom_qmp_usb*qmp);
extern int qmp_usb_find_legacy_child(qcom_qmp_usb*qmp);
extern int qmp_usb_parse_legacy(qcom_qmp_usb*qmp);
extern int qmp_usb_parse_consolidated(qcom_qmp_usb*qmp);
extern void qmp_usb_put_resources(qcom_qmp_usb*qmp);
extern const phy_ops qmp_usb_phy_ops;

#endif

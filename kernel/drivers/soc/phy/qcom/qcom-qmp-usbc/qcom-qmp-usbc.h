/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm QMP USB-C PHY, adapted from Linux mainline. */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_USBC_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_QMP_USBC_H

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<kernel/usb/typec.h>

#include"../headers/phy-qcom-qmp.h"
#include"../headers/phy-qcom-qmp-pcs-v3.h"
#include"../headers/phy-qcom-qmp-pcs-misc-v3.h"
#include"../headers/phy-qcom-qmp-qserdes-com-v2.h"
#include"../headers/phy-qcom-qmp-qserdes-com-v3.h"
#include"../headers/phy-qcom-qmp-qserdes-txrx-v3.h"

#define QMP_USBC_LANES          2U
#define QMP_USBC_LEGACY_RANGES  6U
#define QMP_USBC_MAX_CLOCKS     4U
#define QMP_USBC_MAX_RESETS     2U
#define QMP_USBC_MAX_VREGS      2U
#define QMP_USBC_PIPE_HZ        125000000U
#define QMP_USBC_POLL_US        200U
#define QMP_USBC_TIMEOUT_US     10000U
#define QMP_USBC_ORIENTATION    TYPEC_ORIENTATION_NORMAL
#define SW_PORTSELECT_VAL       BIT(0)
#define SW_PORTSELECT_MUX       BIT(1)

typedef uint16_t qmp_usbc_u16;

enum qmp_usbc_reg_layout{
	QMP_USBC_QPHY_SW_RESET,
	QMP_USBC_QPHY_START_CTRL,
	QMP_USBC_QPHY_PCS_STATUS,
	QMP_USBC_QPHY_PCS_AUTONOMOUS_MODE_CTRL,
	QMP_USBC_QPHY_PCS_LFPS_RXTERM_IRQ_CLEAR,
	QMP_USBC_QPHY_PCS_POWER_DOWN_CONTROL,
	QMP_USBC_QPHY_LAYOUT_SIZE,
};

struct qmp_usbc_offsets{
	qmp_usbc_u16 serdes;
	qmp_usbc_u16 pcs;
	qmp_usbc_u16 pcs_misc;
	qmp_usbc_u16 tx;
	qmp_usbc_u16 rx;
	qmp_usbc_u16 tx2;
	qmp_usbc_u16 rx2;
};

struct qmp_usbc_init_tbl{
	unsigned offset;
	unsigned val;
	const char*name;
	uint8_t lane_mask;
};

#define QMP_USBC_INIT_CFG(_offset,_value) { \
	.offset=(_offset), \
	.val=(_value), \
	.name=#_offset, \
	.lane_mask=0xff, \
}

struct qmp_usbc_vreg{
	const char*supply;
	int init_load_uA;
};

struct qmp_usbc_cfg{
	const char*name;
	const struct qmp_usbc_offsets*offsets;
	const struct qmp_usbc_init_tbl*serdes_tbl;
	unsigned serdes_tbl_num;
	const struct qmp_usbc_init_tbl*tx_tbl;
	unsigned tx_tbl_num;
	const struct qmp_usbc_init_tbl*rx_tbl;
	unsigned rx_tbl_num;
	const struct qmp_usbc_init_tbl*pcs_tbl;
	unsigned pcs_tbl_num;
	const char*const*reset_list;
	unsigned num_resets;
	const struct qmp_usbc_vreg*vreg_list;
	unsigned num_vregs;
	const unsigned*regs;
	const uint8_t*tx_lane_masks;
	const uint8_t*rx_lane_masks;
	bool dual_lane;
};

typedef struct qcom_qmp_usbc{
	device*dev;
	const struct qmp_usbc_cfg*cfg;
	uint8_t*base;
	size_t base_length;
	uint8_t*serdes;
	size_t serdes_length;
	uint8_t*pcs;
	size_t pcs_length;
	uint8_t*pcs_misc;
	size_t pcs_misc_length;
	uint8_t*tx[QMP_USBC_LANES];
	size_t tx_length[QMP_USBC_LANES];
	uint8_t*rx[QMP_USBC_LANES];
	size_t rx_length[QMP_USBC_LANES];
	clk*clks[QMP_USBC_MAX_CLOCKS];
	unsigned num_clks;
	clk*pipe_clk;
	reset_control*resets[QMP_USBC_MAX_RESETS];
	unsigned num_resets;
	regulator*vregs[QMP_USBC_MAX_VREGS];
	unsigned num_vregs;
	clk_fixed_rate pipe_clk_fixed;
	clk_hw*pipe_clk_hw;
	clk_hw*pipe_clk_hws[1];
	clk_provider pipe_clk_provider;
	char*pipe_clk_name;
	of_node provider_node;
	mutex lock;
	phy lane;
	phy*phys[1];
	phy_provider phy_provider;
	typec_switch_dev*typec_sw;
	phy_mode mode;
	typec_orientation orientation;
	unsigned common_users;
	unsigned power_users;
	bool legacy;
	bool powered;
	bool phy_provider_registered;
	bool typec_registered;
	bool pipe_clk_hw_registered;
	bool pipe_clk_provider_registered;
}qcom_qmp_usbc;

extern const struct qmp_usbc_cfg qmp_usbc_msm8998_cfg;
extern const struct qmp_usbc_cfg qmp_usbc_sdm660_cfg;

extern int qmp_usbc_find_legacy_child(qcom_qmp_usbc*qmp);
extern int qmp_usbc_parse_legacy(qcom_qmp_usbc*qmp);
extern int qmp_usbc_parse_modern(qcom_qmp_usbc*qmp);
extern int qmp_usbc_validate(qcom_qmp_usbc*qmp);
extern int qmp_usbc_lane_node(qcom_qmp_usbc*qmp,of_node*out);
extern int qmp_usbc_get_clocks(qcom_qmp_usbc*qmp);
extern int qmp_usbc_get_resets(qcom_qmp_usbc*qmp);
extern int qmp_usbc_get_regulators(qcom_qmp_usbc*qmp);
extern void qmp_usbc_put_resources(qcom_qmp_usbc*qmp);
extern int qmp_usbc_register_pipe_clock(qcom_qmp_usbc*qmp);
extern void qmp_usbc_unregister_pipe_clock(qcom_qmp_usbc*qmp);
extern const struct qmp_usbc_cfg*qmp_usbc_cfg_for_compatible(const char*compatible);
extern const struct qmp_usbc_cfg*qmp_usbc_cfg_for_node(fdt tree,int node);
extern const phy_ops qmp_usbc_phy_ops;
extern int qmp_usbc_common_get(qcom_qmp_usbc*qmp);
extern int qmp_usbc_common_put(qcom_qmp_usbc*qmp);
extern int qmp_usbc_usb_init(phy*lane);
extern void qmp_usbc_usb_exit(phy*lane);
extern int qmp_usbc_usb_power_on(phy*lane);
extern void qmp_usbc_usb_power_off(phy*lane);
extern int qmp_usbc_usb_set_mode(phy*lane,phy_mode mode,unsigned submode);
extern int qmp_usbc_set_orientation(qcom_qmp_usbc*qmp,typec_orientation orientation);
extern int qmp_usbc_typec_switch_set(typec_switch_dev*sw,typec_orientation orientation);
extern int qmp_usbc_register_phy_provider(qcom_qmp_usbc*qmp);
extern int qmp_usbc_unregister_phy_provider(qcom_qmp_usbc*qmp);
extern int qmp_usbc_register_typec(qcom_qmp_usbc*qmp);
extern void qmp_usbc_unregister_typec(qcom_qmp_usbc*qmp);
extern int qmp_usbc_remove(device*dev);

#endif

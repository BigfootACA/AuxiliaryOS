/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_SNPS_FEMTO_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_SNPS_FEMTO_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include<kernel/power/regulator.h>

#include"qcom-snps-femto-data.h"

#define QCOM_SNPS_FEMTO_MAX_OVERRIDES 128

typedef struct phy_override_seq{
	uint8_t offset;
	uint8_t value;
	uint8_t mask;
	bool need_update;
}phy_override_seq;

typedef struct qcom_snps_femto_override{
	uint32_t value;
	uint32_t offset;
}qcom_snps_femto_override;

typedef struct qcom_snps_femto_variant{
	bool vendor;
	const struct override_param_map*tuning_map;
}qcom_snps_femto_variant;

typedef struct qcom_snps_hsphy{
	device*dev;
	const qcom_snps_femto_variant*variant;
	uint8_t*base;
	size_t length;
	clk*cfg_ahb_clk;
	clk*ref_clk;
	clk*ref_clk_src;
	reset_control*reset;
	regulator*vregs[3];
	device_mem*eud_enable;
	const struct override_param_map*tuning_map;
	phy_override_seq tuning[NUM_HSPHY_TUNING_PARAMS];
	qcom_snps_femto_override overrides[QCOM_SNPS_FEMTO_MAX_OVERRIDES];
	unsigned override_count;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	phy_mode mode;
	bool initialized;
}qcom_snps_hsphy;

extern int qcom_snps_hsphy_parse_resources(qcom_snps_hsphy*hsphy);
extern void qcom_snps_put_resources(qcom_snps_hsphy*hsphy);
extern int qcom_snps_read_tuning(qcom_snps_hsphy*hsphy);
extern int qcom_snps_read_overrides(qcom_snps_hsphy*hsphy);
extern int qcom_snps_hsphy_init(phy*lane);
extern void qcom_snps_hsphy_exit(phy*lane);

#endif

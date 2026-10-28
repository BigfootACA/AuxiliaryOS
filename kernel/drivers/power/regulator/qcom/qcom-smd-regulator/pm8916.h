/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * PM8916 RPM-SMD regulator data, adapted from Linux
 * drivers/regulator/qcom_smd-regulator.c.
 */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_PM8916_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_PM8916_H

#include"smd-regulator.h"

#define PM8916_RANGE(_min,_first,_last,_step) { \
	.min_uV=(_min), \
	.step_uV=(_step), \
	.min_sel=(_first), \
	.max_sel=(_last), \
}

static const struct smd_regulator_range pm8916_pldo_ranges[]={
	PM8916_RANGE(1750000,0,127,12500),
};

static const struct smd_regulator_range pm8916_nldo_ranges[]={
	PM8916_RANGE(375000,0,93,12500),
};

static const struct smd_regulator_range pm8916_buck_lvo_smps_ranges[]={
	PM8916_RANGE(375000,0,95,12500),
	PM8916_RANGE(750000,96,127,25000),
};

static const struct smd_regulator_range pm8916_buck_hvo_smps_ranges[]={
	PM8916_RANGE(1550000,0,31,25000),
};

#define PM8916_LDO(_id,_ranges,_n,_supply) { \
	.name="l" #_id, \
	.resource_type=SMD_REG_RESOURCE_LDOA, \
	.resource_id=(_id), \
	.kind=SMD_REG_KIND_VOLTAGE, \
	.ranges=(_ranges), \
	.num_ranges=ARRAY_SIZE(_ranges), \
	.n_voltages=(_n), \
	.supply=(_supply), \
}

#define PM8916_SMPS(_id,_ranges,_n) { \
	.name="s" #_id, \
	.resource_type=SMD_REG_RESOURCE_SMPA, \
	.resource_id=(_id), \
	.kind=SMD_REG_KIND_VOLTAGE, \
	.ranges=(_ranges), \
	.num_ranges=ARRAY_SIZE(_ranges), \
	.n_voltages=(_n), \
	.supply="vdd_s" #_id, \
}

#define PM8916_LDO_SUPPLY_LOW "vdd_l1_l2_l3"
#define PM8916_LDO_SUPPLY_MID "vdd_l4_l5_l6"
#define PM8916_LDO_SUPPLY_HIGH \
	"vdd_l8_l9_l10_l11_l12_l13_l14_l15_l16_l17_l18"

static const struct smd_regulator_hw pm8916_regulators[]={
	PM8916_SMPS(1,pm8916_buck_lvo_smps_ranges,128),
	PM8916_SMPS(2,pm8916_buck_lvo_smps_ranges,128),
	PM8916_SMPS(3,pm8916_buck_lvo_smps_ranges,128),
	PM8916_SMPS(4,pm8916_buck_hvo_smps_ranges,32),
	PM8916_LDO(1,pm8916_nldo_ranges,94,PM8916_LDO_SUPPLY_LOW),
	PM8916_LDO(2,pm8916_nldo_ranges,94,PM8916_LDO_SUPPLY_LOW),
	PM8916_LDO(3,pm8916_nldo_ranges,94,PM8916_LDO_SUPPLY_LOW),
	PM8916_LDO(4,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_MID),
	PM8916_LDO(5,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_MID),
	PM8916_LDO(6,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_MID),
	PM8916_LDO(7,pm8916_pldo_ranges,128,"vdd_l7"),
	PM8916_LDO(8,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(9,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(10,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(11,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(12,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(13,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(14,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(15,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(16,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(17,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
	PM8916_LDO(18,pm8916_pldo_ranges,128,PM8916_LDO_SUPPLY_HIGH),
};

static const struct smd_regulator_table pm8916_regulator_table={
	.rails=pm8916_regulators,
	.num_rails=ARRAY_SIZE(pm8916_regulators),
};

#endif

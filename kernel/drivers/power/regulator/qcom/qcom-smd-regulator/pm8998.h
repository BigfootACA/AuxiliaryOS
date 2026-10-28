/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * PM8998/PMI8998 RPM-SMD regulator data, adapted from Linux
 * drivers/regulator/qcom_smd-regulator.c.
 */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_PM8998_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_PM8998_H

#include"smd-regulator.h"

#define PM8998_RANGE(_min,_first,_last,_step) { \
	.min_uV=(_min), \
	.step_uV=(_step), \
	.min_sel=(_first), \
	.max_sel=(_last), \
}

static const struct smd_regulator_range pm8998_ftsmps_ranges[]={
	PM8998_RANGE(320000,0,258,4000),
};

static const struct smd_regulator_range pm8998_hfsmps_ranges[]={
	PM8998_RANGE(320000,0,215,8000),
};

static const struct smd_regulator_range pm8998_nldo_ranges[]={
	PM8998_RANGE(312000,0,127,8000),
};

static const struct smd_regulator_range pm8998_pldo_ranges[]={
	PM8998_RANGE(1664000,0,255,8000),
};

static const struct smd_regulator_range pm8998_pldo_lv_ranges[]={
	PM8998_RANGE(1256000,0,127,8000),
};

static const struct smd_regulator_range pmi8998_bob_ranges[]={
	PM8998_RANGE(1824000,0,83,32000),
};

#define PM8998_SMPS(_id,_ranges,_n) { \
	.name="s" #_id, \
	.resource_type=SMD_REG_RESOURCE_SMPA, \
	.resource_id=(_id), \
	.kind=SMD_REG_KIND_VOLTAGE, \
	.ranges=(_ranges), \
	.num_ranges=ARRAY_SIZE(_ranges), \
	.n_voltages=(_n), \
	.supply="vdd_s" #_id, \
}

#define PM8998_LDO(_id,_ranges,_n,_supply) { \
	.name="l" #_id, \
	.resource_type=SMD_REG_RESOURCE_LDOA, \
	.resource_id=(_id), \
	.kind=SMD_REG_KIND_VOLTAGE, \
	.ranges=(_ranges), \
	.num_ranges=ARRAY_SIZE(_ranges), \
	.n_voltages=(_n), \
	.supply=(_supply), \
}

#define PM8998_LVS(_id) { \
	.name="lvs" #_id, \
	.resource_type=SMD_REG_RESOURCE_VSA, \
	.resource_id=(_id), \
	.kind=SMD_REG_KIND_SWITCH, \
	.supply="vdd_lvs1_lvs2", \
}

static const struct smd_regulator_hw pm8998_regulators[]={
	PM8998_SMPS(1,pm8998_ftsmps_ranges,259),
	PM8998_SMPS(2,pm8998_ftsmps_ranges,259),
	PM8998_SMPS(3,pm8998_hfsmps_ranges,216),
	PM8998_SMPS(4,pm8998_hfsmps_ranges,216),
	PM8998_SMPS(5,pm8998_hfsmps_ranges,216),
	PM8998_SMPS(6,pm8998_ftsmps_ranges,259),
	PM8998_SMPS(7,pm8998_ftsmps_ranges,259),
	PM8998_SMPS(8,pm8998_ftsmps_ranges,259),
	PM8998_SMPS(9,pm8998_ftsmps_ranges,259),
	PM8998_SMPS(10,pm8998_ftsmps_ranges,259),
	PM8998_SMPS(11,pm8998_ftsmps_ranges,259),
	PM8998_SMPS(12,pm8998_ftsmps_ranges,259),
	PM8998_SMPS(13,pm8998_ftsmps_ranges,259),
	PM8998_LDO(1,pm8998_nldo_ranges,128,"vdd_l1_l27"),
	PM8998_LDO(2,pm8998_nldo_ranges,128,"vdd_l2_l8_l17"),
	PM8998_LDO(3,pm8998_nldo_ranges,128,"vdd_l3_l11"),
	PM8998_LDO(4,pm8998_nldo_ranges,128,"vdd_l4_l5"),
	PM8998_LDO(5,pm8998_nldo_ranges,128,"vdd_l4_l5"),
	PM8998_LDO(6,pm8998_pldo_ranges,256,"vdd_l6"),
	PM8998_LDO(7,pm8998_pldo_lv_ranges,128,"vdd_l7_l12_l14_l15"),
	PM8998_LDO(8,pm8998_nldo_ranges,128,"vdd_l2_l8_l17"),
	PM8998_LDO(9,pm8998_pldo_ranges,256,"vdd_l9"),
	PM8998_LDO(10,pm8998_pldo_ranges,256,"vdd_l10_l23_l25"),
	PM8998_LDO(11,pm8998_nldo_ranges,128,"vdd_l3_l11"),
	PM8998_LDO(12,pm8998_pldo_lv_ranges,128,"vdd_l7_l12_l14_l15"),
	PM8998_LDO(13,pm8998_pldo_ranges,256,"vdd_l13_l19_l21"),
	PM8998_LDO(14,pm8998_pldo_lv_ranges,128,"vdd_l7_l12_l14_l15"),
	PM8998_LDO(15,pm8998_pldo_lv_ranges,128,"vdd_l7_l12_l14_l15"),
	PM8998_LDO(16,pm8998_pldo_ranges,256,"vdd_l16_l28"),
	PM8998_LDO(17,pm8998_nldo_ranges,128,"vdd_l2_l8_l17"),
	PM8998_LDO(18,pm8998_pldo_ranges,256,"vdd_l18_l22"),
	PM8998_LDO(19,pm8998_pldo_ranges,256,"vdd_l13_l19_l21"),
	PM8998_LDO(20,pm8998_pldo_ranges,256,"vdd_l20_l24"),
	PM8998_LDO(21,pm8998_pldo_ranges,256,"vdd_l13_l19_l21"),
	PM8998_LDO(22,pm8998_pldo_ranges,256,"vdd_l18_l22"),
	PM8998_LDO(23,pm8998_pldo_ranges,256,"vdd_l10_l23_l25"),
	PM8998_LDO(24,pm8998_pldo_ranges,256,"vdd_l20_l24"),
	PM8998_LDO(25,pm8998_pldo_ranges,256,"vdd_l10_l23_l25"),
	PM8998_LDO(26,pm8998_nldo_ranges,128,"vdd_l26"),
	PM8998_LDO(27,pm8998_nldo_ranges,128,"vdd_l1_l27"),
	PM8998_LDO(28,pm8998_pldo_ranges,256,"vdd_l16_l28"),
	PM8998_LVS(1),
	PM8998_LVS(2),
};

static const struct smd_regulator_hw pmi8998_regulators[]={
	{
		.name="bob",
		.resource_type=SMD_REG_RESOURCE_BOBB,
		.resource_id=1,
		.kind=SMD_REG_KIND_BOB,
		.ranges=pmi8998_bob_ranges,
		.num_ranges=ARRAY_SIZE(pmi8998_bob_ranges),
		.n_voltages=84,
		.supply="vdd_bob",
	},
};

static const struct smd_regulator_table pm8998_regulator_table={
	.rails=pm8998_regulators,
	.num_rails=ARRAY_SIZE(pm8998_regulators),
};

static const struct smd_regulator_table pmi8998_regulator_table={
	.rails=pmi8998_regulators,
	.num_rails=ARRAY_SIZE(pmi8998_regulators),
};

#endif

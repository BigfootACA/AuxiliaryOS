/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * PM660/PM660L RPM-SMD regulator data, adapted from Linux
 * drivers/regulator/qcom_smd-regulator.c.
 */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_PM660_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_SMD_REGULATOR_PM660_H

#include"smd-regulator.h"

#define PM660_RANGE(_min,_first,_last,_step) { \
	.min_uV=(_min), \
	.step_uV=(_step), \
	.min_sel=(_first), \
	.max_sel=(_last), \
}

static const struct smd_regulator_range pm660_ftsmps_ranges[]={
	PM660_RANGE(355000,0,199,5000),
};

static const struct smd_regulator_range pm660_hfsmps_ranges[]={
	PM660_RANGE(320000,0,216,8000),
};

static const struct smd_regulator_range pm660_ht_nldo_ranges[]={
	PM660_RANGE(312000,0,124,8000),
};

static const struct smd_regulator_range pm660_ht_lvpldo_ranges[]={
	PM660_RANGE(1504000,0,62,8000),
};

static const struct smd_regulator_range pm660_nldo660_ranges[]={
	PM660_RANGE(320000,0,123,8000),
};

static const struct smd_regulator_range pm660_pldo660_ranges[]={
	PM660_RANGE(1504000,0,255,8000),
};

static const struct smd_regulator_range pm660l_bob_ranges[]={
	PM660_RANGE(1800000,0,84,32000),
};

#define PM660_RAIL(_name,_type,_id,_ranges,_n,_supply) { \
	.name=(_name), \
	.resource_type=(_type), \
	.resource_id=(_id), \
	.kind=SMD_REG_KIND_VOLTAGE, \
	.ranges=(_ranges), \
	.num_ranges=ARRAY_SIZE(_ranges), \
	.n_voltages=(_n), \
	.supply=(_supply), \
}

static const struct smd_regulator_hw pm660_regulators[]={
	PM660_RAIL("s1",SMD_REG_RESOURCE_SMPA,1,pm660_ftsmps_ranges,200,"vdd_s1"),
	PM660_RAIL("s2",SMD_REG_RESOURCE_SMPA,2,pm660_ftsmps_ranges,200,"vdd_s2"),
	PM660_RAIL("s3",SMD_REG_RESOURCE_SMPA,3,pm660_ftsmps_ranges,200,"vdd_s3"),
	PM660_RAIL("s4",SMD_REG_RESOURCE_SMPA,4,pm660_hfsmps_ranges,217,"vdd_s4"),
	PM660_RAIL("s5",SMD_REG_RESOURCE_SMPA,5,pm660_hfsmps_ranges,217,"vdd_s5"),
	PM660_RAIL("s6",SMD_REG_RESOURCE_SMPA,6,pm660_hfsmps_ranges,217,"vdd_s6"),
	PM660_RAIL("l1",SMD_REG_RESOURCE_LDOA,1,pm660_nldo660_ranges,124,
		"vdd_l1_l6_l7"),
	PM660_RAIL("l2",SMD_REG_RESOURCE_LDOA,2,pm660_ht_nldo_ranges,125,
		"vdd_l2_l3"),
	PM660_RAIL("l3",SMD_REG_RESOURCE_LDOA,3,pm660_nldo660_ranges,124,
		"vdd_l2_l3"),
	PM660_RAIL("l5",SMD_REG_RESOURCE_LDOA,5,pm660_ht_nldo_ranges,125,
		"vdd_l5"),
	PM660_RAIL("l6",SMD_REG_RESOURCE_LDOA,6,pm660_ht_nldo_ranges,125,
		"vdd_l1_l6_l7"),
	PM660_RAIL("l7",SMD_REG_RESOURCE_LDOA,7,pm660_ht_nldo_ranges,125,
		"vdd_l1_l6_l7"),
	PM660_RAIL("l8",SMD_REG_RESOURCE_LDOA,8,pm660_ht_lvpldo_ranges,63,
		"vdd_l8_l9_l10_l11_l12_l13_l14"),
	PM660_RAIL("l9",SMD_REG_RESOURCE_LDOA,9,pm660_ht_lvpldo_ranges,63,
		"vdd_l8_l9_l10_l11_l12_l13_l14"),
	PM660_RAIL("l10",SMD_REG_RESOURCE_LDOA,10,pm660_ht_lvpldo_ranges,63,
		"vdd_l8_l9_l10_l11_l12_l13_l14"),
	PM660_RAIL("l11",SMD_REG_RESOURCE_LDOA,11,pm660_ht_lvpldo_ranges,63,
		"vdd_l8_l9_l10_l11_l12_l13_l14"),
	PM660_RAIL("l12",SMD_REG_RESOURCE_LDOA,12,pm660_ht_lvpldo_ranges,63,
		"vdd_l8_l9_l10_l11_l12_l13_l14"),
	PM660_RAIL("l13",SMD_REG_RESOURCE_LDOA,13,pm660_ht_lvpldo_ranges,63,
		"vdd_l8_l9_l10_l11_l12_l13_l14"),
	PM660_RAIL("l14",SMD_REG_RESOURCE_LDOA,14,pm660_ht_lvpldo_ranges,63,
		"vdd_l8_l9_l10_l11_l12_l13_l14"),
	PM660_RAIL("l15",SMD_REG_RESOURCE_LDOA,15,pm660_pldo660_ranges,256,
		"vdd_l15_l16_l17_l18_l19"),
	PM660_RAIL("l16",SMD_REG_RESOURCE_LDOA,16,pm660_pldo660_ranges,256,
		"vdd_l15_l16_l17_l18_l19"),
	PM660_RAIL("l17",SMD_REG_RESOURCE_LDOA,17,pm660_pldo660_ranges,256,
		"vdd_l15_l16_l17_l18_l19"),
	PM660_RAIL("l18",SMD_REG_RESOURCE_LDOA,18,pm660_pldo660_ranges,256,
		"vdd_l15_l16_l17_l18_l19"),
	PM660_RAIL("l19",SMD_REG_RESOURCE_LDOA,19,pm660_pldo660_ranges,256,
		"vdd_l15_l16_l17_l18_l19"),
};

static const struct smd_regulator_hw pm660l_regulators[]={
	PM660_RAIL("s1",SMD_REG_RESOURCE_SMPB,1,pm660_ftsmps_ranges,200,"vdd_s1"),
	PM660_RAIL("s2",SMD_REG_RESOURCE_SMPB,2,pm660_ftsmps_ranges,200,"vdd_s2"),
	PM660_RAIL("s3",SMD_REG_RESOURCE_RWCX,0,pm660_ftsmps_ranges,200,
		"vdd_s3_s4"),
	PM660_RAIL("s5",SMD_REG_RESOURCE_RWMX,0,pm660_ftsmps_ranges,200,
		"vdd_s5"),
	PM660_RAIL("l1",SMD_REG_RESOURCE_LDOB,1,pm660_nldo660_ranges,124,
		"vdd_l1_l9_l10"),
	PM660_RAIL("l2",SMD_REG_RESOURCE_LDOB,2,pm660_pldo660_ranges,256,
		"vdd_l2"),
	PM660_RAIL("l3",SMD_REG_RESOURCE_LDOB,3,pm660_pldo660_ranges,256,
		"vdd_l3_l5_l7_l8"),
	PM660_RAIL("l4",SMD_REG_RESOURCE_LDOB,4,pm660_pldo660_ranges,256,
		"vdd_l4_l6"),
	PM660_RAIL("l5",SMD_REG_RESOURCE_LDOB,5,pm660_pldo660_ranges,256,
		"vdd_l3_l5_l7_l8"),
	PM660_RAIL("l6",SMD_REG_RESOURCE_LDOB,6,pm660_pldo660_ranges,256,
		"vdd_l4_l6"),
	PM660_RAIL("l7",SMD_REG_RESOURCE_LDOB,7,pm660_pldo660_ranges,256,
		"vdd_l3_l5_l7_l8"),
	PM660_RAIL("l8",SMD_REG_RESOURCE_LDOB,8,pm660_pldo660_ranges,256,
		"vdd_l3_l5_l7_l8"),
	PM660_RAIL("l9",SMD_REG_RESOURCE_RWLC,0,pm660_ht_nldo_ranges,125,
		"vdd_l1_l9_l10"),
	PM660_RAIL("l10",SMD_REG_RESOURCE_RWLM,0,pm660_ht_nldo_ranges,125,
		"vdd_l1_l9_l10"),
	{
		.name="bob",
		.resource_type=SMD_REG_RESOURCE_BOBB,
		.resource_id=1,
		.kind=SMD_REG_KIND_BOB,
		.ranges=pm660l_bob_ranges,
		.num_ranges=ARRAY_SIZE(pm660l_bob_ranges),
		.n_voltages=85,
		.supply="vdd_bob",
	},
};

static const struct smd_regulator_table pm660_regulator_table={
	.rails=pm660_regulators,
	.num_rails=ARRAY_SIZE(pm660_regulators),
};

static const struct smd_regulator_table pm660l_regulator_table={
	.rails=pm660l_regulators,
	.num_rails=ARRAY_SIZE(pm660l_regulators),
};

#endif

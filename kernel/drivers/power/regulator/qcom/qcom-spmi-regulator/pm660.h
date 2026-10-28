/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm PM660/PM660L SPMI regulator data, from Linux
 * drivers/regulator/qcom_spmi-regulator.c.
 */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_PM660_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_PM660_H

#include"spmi-regulator.h"

static const struct spmi_regulator_rail pm660_regulator_rails[]={
	{"s1",0x1400,"vdd_s1",0},
	{"s2",0x1700,"vdd_s2",0},
	{"s3",0x1a00,"vdd_s3",0},
	{"s4",0x1d00,"vdd_s3",0},
	{"s5",0x2000,"vdd_s5",0},
	{"s6",0x2300,"vdd_s6",0},
	{"l1",0x4000,"vdd_l1_l6_l7",0},
	{"l2",0x4100,"vdd_l2_l3",0},
	{"l3",0x4200,"vdd_l2_l3",0},
	{"l5",0x4400,"vdd_l5",0},
	{"l6",0x4500,"vdd_l1_l6_l7",0},
	{"l7",0x4600,"vdd_l1_l6_l7",0},
	{"l8",0x4700,"vdd_l8_l9_l10_l11_l12_l13_l14",0},
	{"l9",0x4800,"vdd_l8_l9_l10_l11_l12_l13_l14",0},
	{"l10",0x4900,"vdd_l8_l9_l10_l11_l12_l13_l14",0},
	{"l11",0x4a00,"vdd_l8_l9_l10_l11_l12_l13_l14",0},
	{"l12",0x4b00,"vdd_l8_l9_l10_l11_l12_l13_l14",0},
	{"l13",0x4c00,"vdd_l8_l9_l10_l11_l12_l13_l14",0},
	{"l14",0x4d00,"vdd_l8_l9_l10_l11_l12_l13_l14",0},
	{"l15",0x4e00,"vdd_l15_l16_l17_l18_l19",0},
	{"l16",0x4f00,"vdd_l15_l16_l17_l18_l19",0},
	{"l17",0x5000,"vdd_l15_l16_l17_l18_l19",0},
	{"l18",0x5100,"vdd_l15_l16_l17_l18_l19",0},
	{"l19",0x5200,"vdd_l15_l16_l17_l18_l19",0},
};

static const struct spmi_regulator_table pm660_regulator_table={
	.rails=pm660_regulator_rails,
	.num_rails=ARRAY_SIZE(pm660_regulator_rails),
};

static const struct spmi_regulator_rail pm660l_regulator_rails[]={
	{"s1",0x1400,"vdd_s1",0},
	{"s2",0x1700,"vdd_s2",0},
	{"s3",0x1a00,"vdd_s3",0},
	{"s4",0x1d00,"vdd_s4",0},
	{"s5",0x2000,"vdd_s5",0},
	{"l1",0x4000,"vdd_l1_l9_l10",0},
	{"l2",0x4100,"vdd_l2",0},
	{"l3",0x4200,"vdd_l3_l5_l7_l8",0},
	{"l4",0x4300,"vdd_l4_l6",0},
	{"l5",0x4400,"vdd_l3_l5_l7_l8",0},
	{"l6",0x4500,"vdd_l4_l6",0},
	{"l7",0x4600,"vdd_l3_l5_l7_l8",0},
	{"l8",0x4700,"vdd_l3_l5_l7_l8",0},
	{"l9",0x4800,"vdd_l1_l9_l10",0},
	{"l10",0x4900,"vdd_l1_l9_l10",0},
};

static const struct spmi_regulator_table pm660l_regulator_table={
	.rails=pm660l_regulator_rails,
	.num_rails=ARRAY_SIZE(pm660l_regulator_rails),
};

#endif

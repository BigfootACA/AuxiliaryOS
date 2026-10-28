/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm PM8916 SPMI regulator data, from Linux
 * drivers/regulator/qcom_spmi-regulator.c.
 */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_PM8916_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_PM8916_H

#include"spmi-regulator.h"

static const struct spmi_regulator_rail pm8916_regulator_rails[]={
	{"s1",0x1400,"vdd_s1",0},
	{"s2",0x1700,"vdd_s2",0},
	{"s3",0x1a00,"vdd_s3",0},
	{"s4",0x1d00,"vdd_s4",0},
	{"l1",0x4000,"vdd_l1_l3",0},
	{"l2",0x4100,"vdd_l2",0},
	{"l3",0x4200,"vdd_l1_l3",0},
	{"l4",0x4300,"vdd_l4_l5_l6",0},
	{"l5",0x4400,"vdd_l4_l5_l6",0},
	{"l6",0x4500,"vdd_l4_l5_l6",0},
	{"l7",0x4600,"vdd_l7",0},
	{"l8",0x4700,"vdd_l8_l11_l14_l15_l16",0},
	{"l9",0x4800,"vdd_l9_l10_l12_l13_l17_l18",0},
	{"l10",0x4900,"vdd_l9_l10_l12_l13_l17_l18",0},
	{"l11",0x4a00,"vdd_l8_l11_l14_l15_l16",0},
	{"l12",0x4b00,"vdd_l9_l10_l12_l13_l17_l18",0},
	{"l13",0x4c00,"vdd_l9_l10_l12_l13_l17_l18",0},
	{"l14",0x4d00,"vdd_l8_l11_l14_l15_l16",0},
	{"l15",0x4e00,"vdd_l8_l11_l14_l15_l16",0},
	{"l16",0x4f00,"vdd_l8_l11_l14_l15_l16",0},
	{"l17",0x5000,"vdd_l9_l10_l12_l13_l17_l18",0},
	{"l18",0x5100,"vdd_l9_l10_l12_l13_l17_l18",0},
};

static const struct spmi_regulator_table pm8916_regulator_table={
	.rails=pm8916_regulator_rails,
	.num_rails=ARRAY_SIZE(pm8916_regulator_rails),
};

#endif

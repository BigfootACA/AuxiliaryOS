/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm PM8005 SPMI regulator data, from Linux
 * drivers/regulator/qcom_spmi-regulator.c.
 */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_PM8005_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_PM8005_H

#include"spmi-regulator.h"

static const struct spmi_regulator_rail pm8005_regulator_rails[]={
	{"s1",0x1400,"vdd_s1",0},
	{"s2",0x1700,"vdd_s2",0},
	{"s3",0x1a00,"vdd_s3",0},
	{"s4",0x1d00,"vdd_s4",0},
};

static const struct spmi_regulator_table pm8005_regulator_table={
	.rails=pm8005_regulator_rails,
	.num_rails=ARRAY_SIZE(pm8005_regulator_rails),
};

#endif

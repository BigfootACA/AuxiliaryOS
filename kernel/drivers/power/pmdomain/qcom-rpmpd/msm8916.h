/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMPD_MSM8916_H
#define KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMPD_MSM8916_H

#include"rpmpd.h"

#define RPMPD_CORNER_MAX_STATE 6U

static const struct rpmpd_hw msm8916_rpmpd_hw[]={
	[0]={.name="cx",.res_type=RPMPD_SMPA,.res_id=1,
	     .key=RPMPD_KEY_CORNER,.peer=1,.parent=-1},
	[1]={.name="cx_ao",.res_type=RPMPD_SMPA,.res_id=1,
	     .key=RPMPD_KEY_CORNER,.peer=0,.parent=-1,.active_only=true},
	[2]={.name="cx_vfc",.res_type=RPMPD_SMPA,.res_id=1,
	     .key=RPMPD_KEY_FLOOR_CORNER,.peer=-1,.parent=-1},
	[3]={.name="mx",.res_type=RPMPD_LDOA,.res_id=3,
	     .key=RPMPD_KEY_CORNER,.peer=4,.parent=-1},
	[4]={.name="mx_ao",.res_type=RPMPD_LDOA,.res_id=3,
	     .key=RPMPD_KEY_CORNER,.peer=3,.parent=-1,.active_only=true},
};

static const struct rpmpd_desc msm8916_rpmpd_desc={
	.hw=msm8916_rpmpd_hw,
	.num_domains=ARRAY_SIZE(msm8916_rpmpd_hw),
	.max_state=RPMPD_CORNER_MAX_STATE,
};

#endif

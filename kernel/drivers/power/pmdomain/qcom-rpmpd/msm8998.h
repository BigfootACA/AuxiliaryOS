/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMPD_MSM8998_H
#define KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMPD_MSM8998_H

#include"rpmpd.h"

#define RPMPD_BINNING_MAX_STATE 512U

static const struct rpmpd_hw msm8998_rpmpd_hw[]={
	[0]={.name="cx",.res_type=RPMPD_RWCX,.res_id=0,
	     .key=RPMPD_KEY_LEVEL,.peer=1,.parent=-1},
	[1]={.name="cx_ao",.res_type=RPMPD_RWCX,.res_id=0,
	     .key=RPMPD_KEY_LEVEL,.peer=0,.parent=-1,.active_only=true},
	[2]={.name="cx_vfl",.res_type=RPMPD_RWCX,.res_id=0,
	     .key=RPMPD_KEY_FLOOR_LEVEL,.peer=-1,.parent=-1},
	[3]={.name="mx",.res_type=RPMPD_RWMX,.res_id=0,
	     .key=RPMPD_KEY_LEVEL,.peer=4,.parent=-1},
	[4]={.name="mx_ao",.res_type=RPMPD_RWMX,.res_id=0,
	     .key=RPMPD_KEY_LEVEL,.peer=3,.parent=-1,.active_only=true},
	[5]={.name="mx_vfl",.res_type=RPMPD_RWMX,.res_id=0,
	     .key=RPMPD_KEY_FLOOR_LEVEL,.peer=-1,.parent=-1},
	[6]={.name="ssc_cx",.res_type=RPMPD_RWSC,.res_id=0,
	     .key=RPMPD_KEY_LEVEL,.peer=-1,.parent=-1},
	[7]={.name="ssc_cx_vfl",.res_type=RPMPD_RWSC,.res_id=0,
	     .key=RPMPD_KEY_FLOOR_LEVEL,.peer=-1,.parent=-1},
	[8]={.name="ssc_mx",.res_type=RPMPD_RWSM,.res_id=0,
	     .key=RPMPD_KEY_LEVEL,.peer=-1,.parent=-1},
	[9]={.name="ssc_mx_vfl",.res_type=RPMPD_RWSM,.res_id=0,
	     .key=RPMPD_KEY_FLOOR_LEVEL,.peer=-1,.parent=-1},
};

static const struct rpmpd_desc msm8998_rpmpd_desc={
	.hw=msm8998_rpmpd_hw,
	.num_domains=ARRAY_SIZE(msm8998_rpmpd_hw),
	.max_state=RPMPD_BINNING_MAX_STATE,
};

#endif

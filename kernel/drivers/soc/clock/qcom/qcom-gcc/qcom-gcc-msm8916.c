/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-msm8916.h"

static const qcom_gcc_profile*const profiles[]={
	&msm8916_profile,
};

const qcom_gcc_profile_group qcom_gcc_msm8916_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
};

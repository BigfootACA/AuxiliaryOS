/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-sm8650.h"

static const qcom_gcc_profile*const profiles[]={
	&sm8650_profile,
};

const qcom_gcc_profile_group qcom_gcc_sm8650_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
};

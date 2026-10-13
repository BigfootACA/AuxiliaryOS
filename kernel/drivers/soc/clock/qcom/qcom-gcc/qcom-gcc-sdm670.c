/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-sdm670.h"

static const qcom_gcc_profile*const profiles[]={
	&sdm670_profile,
};

const qcom_gcc_profile_group qcom_gcc_sdm670_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
};

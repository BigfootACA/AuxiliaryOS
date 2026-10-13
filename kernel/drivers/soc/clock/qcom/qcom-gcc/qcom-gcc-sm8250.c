/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-sm8250.h"

static const qcom_gcc_profile*const profiles[]={
	&sm8250_profile,
};

const qcom_gcc_profile_group qcom_gcc_sm8250_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
};

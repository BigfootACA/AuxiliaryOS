/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-kaanapali.h"

static const qcom_gcc_profile*const profiles[]={
	&kaanapali_profile,
};

const qcom_gcc_profile_group qcom_gcc_kaanapali_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
	.bindings=kaanapali_bindings,
	.num_bindings=ARRAY_SIZE(kaanapali_bindings),
};

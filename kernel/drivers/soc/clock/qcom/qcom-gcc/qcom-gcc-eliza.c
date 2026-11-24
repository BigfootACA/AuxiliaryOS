/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-eliza.h"

static const qcom_gcc_profile*const profiles[]={
	&eliza_profile,
};

const qcom_gcc_profile_group qcom_gcc_eliza_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
	.bindings=eliza_bindings,
	.num_bindings=ARRAY_SIZE(eliza_bindings),
};

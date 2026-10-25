/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-display.h"

static const qcom_gcc_profile*const profiles[]={
	&sc8180x_disp_profile,
	&sm8150_disp_profile,
	&sm8250_disp_profile,
	&sm8350_disp_profile,
	&sm8750_disp_profile,
};

const qcom_gcc_profile_group qcom_gcc_display_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
	.bindings=sm8750_disp_bindings,
	.num_bindings=ARRAY_SIZE(sm8750_disp_bindings),
};

static const qcom_gcc_profile*const sm8550_profiles[]={
	&sm8550_disp_profile,
};

const qcom_gcc_profile_group qcom_gcc_display_sm8550_profiles={
	.profiles=sm8550_profiles,
	.count=ARRAY_SIZE(sm8550_profiles),
	.bindings=sm8550_disp_bindings,
	.num_bindings=ARRAY_SIZE(sm8550_disp_bindings),
};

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

/* Downstream bindings name the multimedia rails as supplies; ARC levels are LOW_SVS plus one. */
static const qcom_gcc_supply registration_supplies[]={
	{"vdd_mm",65U},{"vdd_mx",65U},
};

const qcom_gcc_profile_group qcom_gcc_display_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
	.bindings=sm8750_disp_bindings,
	.num_bindings=ARRAY_SIZE(sm8750_disp_bindings),
	.registration_supplies=registration_supplies,
	.num_registration_supplies=ARRAY_SIZE(registration_supplies),
};

static const qcom_gcc_profile*const sm8550_profiles[]={
	&sm8550_disp_profile,
};

static const qcom_gcc_supply sm8550_disp_supplies[]={
	{"vdd_mm",65U},{"vdd_mxa",65U},
};

const qcom_gcc_profile_group qcom_gcc_display_sm8550_profiles={
	.profiles=sm8550_profiles,
	.count=ARRAY_SIZE(sm8550_profiles),
	.bindings=sm8550_disp_bindings,
	.num_bindings=ARRAY_SIZE(sm8550_disp_bindings),
	.supplies=sm8550_disp_supplies,
	.num_supplies=ARRAY_SIZE(sm8550_disp_supplies),
};

static const qcom_gcc_profile*const eliza_profiles[]={
	&eliza_disp_profile,
};

const qcom_gcc_profile_group qcom_gcc_display_eliza_profiles={
	.profiles=eliza_profiles,
	.count=ARRAY_SIZE(eliza_profiles),
	.bindings=eliza_disp_bindings,
	.num_bindings=ARRAY_SIZE(eliza_disp_bindings),
};

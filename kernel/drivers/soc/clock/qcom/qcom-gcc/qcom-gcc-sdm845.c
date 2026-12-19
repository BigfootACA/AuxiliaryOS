/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-sdm845.h"
#include"qcom-gcc-sdm845-controllers.h"
#include"qcom-gcc-sdm845-controllers/sdm845-gpu-legacy.h"

static const qcom_gcc_profile*const profiles[]={
	&sdm845_profile,
	&sdm845_gpu_profile,
	&sdm845_video_profile,
	&sdm845_cam_profile,
	&sm8250_cam_profile,
	&sm8750_cam_profile,
	&sm8750_cambistmclk_profile,
	&sdm845_disp_profile,
	&sdm845_lpass_profile,
};

/* Downstream bindings name the multimedia rails as supplies; ARC levels are LOW_SVS plus one. */
static const qcom_gcc_supply registration_supplies[]={
	{"vdd_mm",65U},{"vdd_mx",65U},{"vdd_mxc",65U},
};

const qcom_gcc_profile_group qcom_gcc_sdm845_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
	.bindings=sm8750_cam_bindings,
	.num_bindings=ARRAY_SIZE(sm8750_cam_bindings),
	.registration_supplies=registration_supplies,
	.num_registration_supplies=ARRAY_SIZE(registration_supplies),
};

const qcom_gcc_profile_group qcom_gcc_sdm845_gpu_legacy_profiles={
	.profiles=sdm845_gpu_legacy_profiles,.count=ARRAY_SIZE(sdm845_gpu_legacy_profiles),
	.bindings=sdm845_gpu_legacy_bindings,.num_bindings=ARRAY_SIZE(sdm845_gpu_legacy_bindings),
	.supplies=sdm845_gpu_legacy_supplies,.num_supplies=ARRAY_SIZE(sdm845_gpu_legacy_supplies),
};

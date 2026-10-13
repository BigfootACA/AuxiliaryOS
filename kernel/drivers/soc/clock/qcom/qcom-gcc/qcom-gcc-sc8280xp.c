/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-sc8280xp.h"
#include"qcom-gcc-sc8280xp-controllers.h"

static const qcom_gcc_profile*const profiles[]={
	&sc8280xp_profile,
	&sc8280xp_gpu_profile,
	&sc8280xp_video_profile,
	&sm8350_video_profile,
	&sc8280xp_cam_profile,
	&sc8280xp_disp0_profile,
	&sc8280xp_disp1_profile,
	&sc8280xp_lpass_audio_profile,
	&sc8280xp_lpass_profile,
};

const qcom_gcc_profile_group qcom_gcc_sc8280xp_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
};

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-sc7280.h"
#include"qcom-gcc-sc7280-controllers.h"

static const qcom_gcc_profile*const profiles[]={
	&sc7280_profile,
	&sc7280_gpu_profile,
	&sc7280_video_profile,
	&sc7280_cam_profile,
	&sc7280_disp_profile,
	&sc7280_lpass_profile,
	&sc7280_lpass_audio_profile,
	&qcm6490_lpass_audio_profile,
	&sc7280_lpass_aon_profile,
	&sc7280_lpass_core_profile,
	&sc7280_lpass_hm_profile,
};

const qcom_gcc_profile_group qcom_gcc_sc7280_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
};

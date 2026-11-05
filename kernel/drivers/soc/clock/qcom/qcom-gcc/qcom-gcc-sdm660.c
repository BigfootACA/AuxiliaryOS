/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"qcom-gcc-types.h"
#include"qcom-gcc-sdm660.h"

static const qcom_gcc_profile sdm630_profile={
	"qcom,gcc-sdm630",sdm660_clocks,136U,sdm660_parents,71U,
	sdm660_rates,ARRAY_SIZE(sdm660_rates),sdm660_dividers,
	ARRAY_SIZE(sdm660_dividers),sdm660_resets,ARRAY_SIZE(sdm660_resets),
	sdm660_gdscs,ARRAY_SIZE(sdm660_gdscs),sdm660_gdsc_cxcs,0U,
	sdm660_gdsc_resets,0U,NULL,0U,sdm660_inits,ARRAY_SIZE(sdm660_inits),1U,false,
};

static const qcom_gcc_profile*const profiles[]={
	&sdm660_profile,
	&sdm630_profile,
};

const qcom_gcc_profile_group qcom_gcc_sdm660_profiles={
	.profiles=profiles,
	.count=ARRAY_SIZE(profiles),
};

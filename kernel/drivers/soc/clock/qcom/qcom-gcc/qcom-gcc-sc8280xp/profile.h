#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_SC8280XP_PROFILE_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_SC8280XP_PROFILE_H

#include "clocks-resets-domains.h"

static const uint32_t sc8280xp_gdsc_cxcs[]={
	0U,
};
static const uint16_t sc8280xp_gdsc_resets[]={
	0U,
};
static const qcom_gcc_profile sc8280xp_profile={"qcom,gcc-sc8280xp",sc8280xp_clocks,389U,sc8280xp_parents,441U,sc8280xp_rates,
	ARRAY_SIZE(sc8280xp_rates),sc8280xp_dividers,ARRAY_SIZE(sc8280xp_dividers),sc8280xp_resets,79U,sc8280xp_gdscs,24U,
	sc8280xp_gdsc_cxcs,0U,sc8280xp_gdsc_resets,0U,NULL,0U,sc8280xp_inits,9U,1U,false};

#endif

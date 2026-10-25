/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SM8550_DATA_SOC_DATA_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_SM8550_DATA_SOC_DATA_H

#include"pin-groups.h"

static const struct msm_gpio_wakeirq_map sm8550_pdc_map[]={
	{0,118},{2,90},{3,101},{8,60},{9,67},{11,103},{14,136},{15,78},
	{16,138},{17,80},{18,71},{19,59},{25,57},{26,74},{27,76},{28,62},
	{31,88},{32,63},{35,124},{39,92},{40,77},{41,83},{43,86},{44,75},
	{45,93},{46,96},{47,64},{48,110},{51,89},{55,95},{56,68},{59,87},
	{60,65},{62,100},{63,81},{67,79},{71,102},{73,82},{75,72},{79,140},
	{82,105},{83,104},{84,126},{85,142},{86,106},{87,107},{88,61},{89,111},
	{95,108},{96,109},{98,97},{99,58},{107,139},{119,94},{120,135},{133,52},
	{137,84},{148,66},{150,73},{153,70},{154,53},{155,69},{156,54},{159,55},
	{162,56},{166,116},{169,119},{171,120},{172,85},{174,98},{176,112},{177,51},
	{181,114},{182,115},{185,117},{187,91},{188,123},{190,127},{191,113},{192,128},
	{193,129},{196,133},{197,134},{198,50},{199,99},{200,49},{201,48},{203,125},
	{205,141},{206,137},{207,47},{208,121},{209,122},
};

static const struct msm_gpio_wakeirq_map sm8550_downstream_pdc_map[]={
	{0,118},{2,90},{3,101},{8,60},{9,67},{11,103},{14,136},{15,78},
	{16,138},{17,80},{18,71},{19,59},{25,57},{26,74},{27,76},{28,62},
	{31,111},{32,63},{35,124},{39,92},{40,77},{41,83},{43,86},{44,75},
	{45,93},{46,96},{47,64},{48,110},{51,89},{55,95},{56,68},{59,87},
	{60,65},{62,100},{63,81},{67,79},{71,102},{73,82},{75,72},{79,140},
	{82,105},{83,104},{84,126},{85,142},{86,106},{87,107},{88,61},{89,88},
	{95,108},{96,109},{98,97},{99,58},{107,139},{119,94},{120,135},{133,52},
	{137,84},{148,66},{150,73},{153,70},{154,53},{155,69},{156,54},{159,55},
	{162,56},{166,116},{169,119},{171,120},{172,85},{174,98},{176,112},{177,51},
	{181,114},{182,115},{185,117},{187,91},{188,123},{190,127},{191,113},{192,128},
	{193,129},{196,133},{197,134},{198,50},{199,99},{200,49},{201,48},{203,125},
	{205,141},{206,137},{207,47},{208,121},{209,122},
};

const struct msm_pinctrl_soc_data qcom_sm8550_pinctrl={
	.pins=sm8550_pins,
	.npins=ARRAY_SIZE(sm8550_pins),
	.functions=sm8550_functions,
	.nfunctions=ARRAY_SIZE(sm8550_functions),
	.groups=sm8550_groups,
	.ngroups=ARRAY_SIZE(sm8550_groups),
	.ngpios=211,
	.wakeirq_map=sm8550_pdc_map,
	.nwakeirq_map=ARRAY_SIZE(sm8550_pdc_map),
	.egpio_func=9,
};

/* The downstream binding maps the whole TLMM block, its pins 1 MiB in. */
const struct msm_pinctrl_soc_data qcom_sm8550_downstream_pinctrl={
	.pins=sm8550_pins,
	.npins=ARRAY_SIZE(sm8550_pins),
	.functions=sm8550_functions,
	.nfunctions=ARRAY_SIZE(sm8550_functions),
	.groups=sm8550_groups,
	.ngroups=ARRAY_SIZE(sm8550_groups),
	.ngpios=211,
	.wakeirq_map=sm8550_downstream_pdc_map,
	.nwakeirq_map=ARRAY_SIZE(sm8550_downstream_pdc_map),
	.egpio_func=9,
	.reg_base=0x100000,
};

const struct msm_pinctrl_soc_data qcom_sm8550_downstream_pinctrl_v2={
	.pins=sm8550_pins,
	.npins=ARRAY_SIZE(sm8550_pins),
	.functions=sm8550_functions,
	.nfunctions=ARRAY_SIZE(sm8550_functions),
	.groups=sm8550_groups,
	.ngroups=ARRAY_SIZE(sm8550_groups),
	.ngpios=211,
	.wakeirq_map=sm8550_pdc_map,
	.nwakeirq_map=ARRAY_SIZE(sm8550_pdc_map),
	.egpio_func=9,
	.reg_base=0x100000,
};

#endif

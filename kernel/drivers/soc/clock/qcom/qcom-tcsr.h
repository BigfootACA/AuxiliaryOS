/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-2-Clause) */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_TCSR_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_TCSR_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>

typedef struct qcom_tcsr_variant{
	const char*const*names;
	const uint32_t*offsets;
	unsigned count;
	uint32_t last_reg;
	bool parentless;
	bool first_parentless;
}qcom_tcsr_variant;

extern const qcom_tcsr_variant qcom_tcsr_sm8650;
extern const qcom_tcsr_variant qcom_tcsr_pineapple;
extern const qcom_tcsr_variant qcom_tcsr_eliza;
extern const qcom_tcsr_variant qcom_tcsr_kera;
extern const qcom_tcsr_variant qcom_tcsr_kaanapali;
extern const qcom_tcsr_variant qcom_tcsr_canoe;

#endif

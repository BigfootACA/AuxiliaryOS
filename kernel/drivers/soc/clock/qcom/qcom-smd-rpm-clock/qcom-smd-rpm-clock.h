/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_SMD_RPM_CLOCK_QCOM_SMD_RPM_CLOCK_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_SMD_RPM_CLOCK_QCOM_SMD_RPM_CLOCK_H

#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>

#define RPM_CLK_RES_BUS      0x316b6c63U
#define RPM_CLK_RES_MEM      0x326b6c63U
#define RPM_CLK_RES_MISC     0x306b6c63U
#define RPM_CLK_RES_BUF_A    0x616b6c63U
#define RPM_CLK_KEY_RATE     0x007a484bU
#define RPM_CLK_KEY_ENABLE   0x62616e45U
#define RPM_CLK_KEY_STATE    0x54415453U
#define RPM_CLK_KEY_PIN      0x62636370U
#define RPM_CLK_KEY_SOFTWARE_ENABLE 0x6e657773U

typedef struct qcom_rpm_clock_desc{
	const char*name;
	uint16_t clock_id;
	uint32_t resource_type;
	uint32_t resource_id;
	uint32_t rate;
	uint32_t key;
	int16_t peer;
	bool branch;
	bool active_only;
	bool no_handoff;
	bool critical;
}qcom_rpm_clock_desc;

typedef struct qcom_rpm_clock_profile{
	const qcom_rpm_clock_desc*clocks;
	unsigned count;
}qcom_rpm_clock_profile;

/* RPM rate parameters are in kHz. */
static inline uint32_t qcom_rpm_clock_khz(uint64_t rate){
	return (uint32_t)((rate+999U)/1000U);
}

#endif

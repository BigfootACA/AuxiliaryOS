/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_OSM_L3_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_OSM_L3_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>

#define QCOM_L3_LUT_MAX_ENTRIES 40U
#define QCOM_L3_REG_ENABLE 0x0U
#define QCOM_OSM_LUT_ROW_SIZE 32U
#define QCOM_OSM_REG_FREQ_LUT 0x110U
#define QCOM_OSM_REG_PERF_STATE 0x920U
#define QCOM_EPSS_LUT_ROW_SIZE 4U
#define QCOM_EPSS_REG_L3_VOTE 0x90U
#define QCOM_EPSS_REG_FREQ_LUT 0x100U
#define QCOM_EPSS_REG_PERF_STATE 0x320U

typedef uint32_t(*qcom_l3_lut_read)(void*context,uint32_t offset);

extern int qcom_l3_lut_parse(
	uint64_t*lut,size_t capacity,size_t*max_state,uint64_t xo,uint64_t alternate,
	qcom_l3_lut_read read,void*context,uint32_t reg,uint32_t row_size
);
extern int qcom_l3_layout_range(
	uint32_t reg_freq_lut,uint32_t row_size,uint32_t reg_perf_state,
	size_t*required
);
extern bool qcom_l3_enabled(uint32_t enable);
extern uint32_t qcom_l3_peak_max(const uint32_t*peaks,size_t count);
extern uint32_t qcom_l3_state_for(
	const uint64_t*lut,size_t max_state,size_t buswidth,uint32_t peak
);

#endif

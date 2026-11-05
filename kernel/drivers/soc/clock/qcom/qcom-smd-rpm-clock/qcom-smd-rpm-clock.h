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

/* RPM rate parameters are in kHz. */
static inline uint32_t qcom_rpm_clock_khz(uint64_t rate){
	return (uint32_t)((rate+999U)/1000U);
}

/*
 * Clock ids match qcom,rpmcc.h. Interconnect clocks are managed by ICC.
 */
static const qcom_rpm_clock_desc qcom_rpm_msm8916_clocks[]={
	{"rpm_xo_clk_src",0,RPM_CLK_RES_MISC,0,19200000,RPM_CLK_KEY_ENABLE,1,true,false,true,true},
	{"rpm_xo_a_clk_src",1,RPM_CLK_RES_MISC,0,19200000,RPM_CLK_KEY_ENABLE,0,true,true,true,true},
	{"rpm_qdss_clk",8,RPM_CLK_RES_MISC,1,INT_MAX,RPM_CLK_KEY_STATE,9,false,false,false,false},
	{"rpm_qdss_a_clk",9,RPM_CLK_RES_MISC,1,INT_MAX,RPM_CLK_KEY_STATE,8,false,true,false,false},
	{"rpm_bb_clk1",10,RPM_CLK_RES_BUF_A,1,19200000,RPM_CLK_KEY_SOFTWARE_ENABLE,11,true,false,false,false},
	{"rpm_bb_clk1_a",11,RPM_CLK_RES_BUF_A,1,19200000,RPM_CLK_KEY_SOFTWARE_ENABLE,10,true,true,false,false},
	{"rpm_bb_clk2",12,RPM_CLK_RES_BUF_A,2,19200000,RPM_CLK_KEY_SOFTWARE_ENABLE,13,true,false,false,false},
	{"rpm_bb_clk2_a",13,RPM_CLK_RES_BUF_A,2,19200000,RPM_CLK_KEY_SOFTWARE_ENABLE,12,true,true,false,false},
	{"rpm_rf_clk1",14,RPM_CLK_RES_BUF_A,4,19200000,RPM_CLK_KEY_SOFTWARE_ENABLE,15,true,false,false,false},
	{"rpm_rf_clk1_a",15,RPM_CLK_RES_BUF_A,4,19200000,RPM_CLK_KEY_SOFTWARE_ENABLE,14,true,true,false,false},
	{"rpm_rf_clk2",16,RPM_CLK_RES_BUF_A,5,19200000,RPM_CLK_KEY_SOFTWARE_ENABLE,17,true,false,false,false},
	{"rpm_rf_clk2_a",17,RPM_CLK_RES_BUF_A,5,19200000,RPM_CLK_KEY_SOFTWARE_ENABLE,16,true,true,false,false},
	{"rpm_bb_clk1_pin",18,RPM_CLK_RES_BUF_A,1,19200000,RPM_CLK_KEY_PIN,19,true,false,false,false},
	{"rpm_bb_clk1_a_pin",19,RPM_CLK_RES_BUF_A,1,19200000,RPM_CLK_KEY_PIN,18,true,true,false,false},
	{"rpm_bb_clk2_pin",20,RPM_CLK_RES_BUF_A,2,19200000,RPM_CLK_KEY_PIN,21,true,false,false,false},
	{"rpm_bb_clk2_a_pin",21,RPM_CLK_RES_BUF_A,2,19200000,RPM_CLK_KEY_PIN,20,true,true,false,false},
	{"rpm_rf_clk1_pin",22,RPM_CLK_RES_BUF_A,4,19200000,RPM_CLK_KEY_PIN,23,true,false,false,false},
	{"rpm_rf_clk1_a_pin",23,RPM_CLK_RES_BUF_A,4,19200000,RPM_CLK_KEY_PIN,22,true,true,false,false},
	{"rpm_rf_clk2_pin",24,RPM_CLK_RES_BUF_A,5,19200000,RPM_CLK_KEY_PIN,25,true,false,false,false},
	{"rpm_rf_clk2_a_pin",25,RPM_CLK_RES_BUF_A,5,19200000,RPM_CLK_KEY_PIN,24,true,true,false,false},
};

#define QCOM_RPM_CLOCK_COUNT ARRAY_SIZE(qcom_rpm_msm8916_clocks)

#endif

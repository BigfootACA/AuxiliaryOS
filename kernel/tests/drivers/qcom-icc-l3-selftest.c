/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../drivers/soc/interconnect/qcom/osm-l3.h"
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<stdlib.h>
#include<string.h>

#define L3_TEST_REGS 1024U
#define L3_TEST_XO 19200000ULL
#define L3_TEST_ALT 50000000ULL

typedef struct l3_test_ram{
	uint32_t regs[L3_TEST_REGS];
}l3_test_ram;

static uint32_t l3_test_read(void*context,uint32_t offset){
	const l3_test_ram*ram=context;
	if(offset%sizeof(uint32_t)||offset/sizeof(uint32_t)>=L3_TEST_REGS)return 0;
	return ram->regs[offset/sizeof(uint32_t)];
}

static void l3_test_row(l3_test_ram*ram,uint32_t reg,uint32_t row,uint32_t value){
	ram->regs[(reg+row)/sizeof(uint32_t)]=value;
}

static int qcom_icc_l3_selftest(void){
	unsigned passed=0,failed=0;
	l3_test_ram*ram=zalloc(sizeof(*ram));
	uint64_t lut[QCOM_L3_LUT_MAX_ENTRIES];
	uint32_t peaks[3];
	size_t states=0,required=0;
	int r;
	#define check(c,...) do{ \
		if(c)passed++; \
		else{failed++;log_error("FAIL: " __VA_ARGS__);} \
	}while(0)
	if(!ram)return ENOMEM;
	check(QCOM_OSM_LUT_ROW_SIZE==32&&QCOM_EPSS_LUT_ROW_SIZE==4,
		"LUT row sizes changed");
	check(QCOM_OSM_REG_PERF_STATE==0x920&&QCOM_EPSS_REG_PERF_STATE==0x320&&
		QCOM_EPSS_REG_L3_VOTE==0x90,"register layouts changed");
	check(qcom_l3_layout_range(QCOM_OSM_REG_FREQ_LUT,QCOM_OSM_LUT_ROW_SIZE,
		QCOM_OSM_REG_PERF_STATE,&required)==0&&required==0x924,
		"OSM register range is wrong");
	check(qcom_l3_layout_range(QCOM_EPSS_REG_FREQ_LUT,QCOM_EPSS_LUT_ROW_SIZE,
		QCOM_EPSS_REG_PERF_STATE,&required)==0&&required==0x324,
		"EPSS performance-state range is wrong");
	check(qcom_l3_layout_range(QCOM_EPSS_REG_FREQ_LUT,QCOM_EPSS_LUT_ROW_SIZE,
		QCOM_EPSS_REG_L3_VOTE,&required)==0&&required==0x1a0,
		"EPSS L3-vote range is wrong");
	check(qcom_l3_layout_range(QCOM_OSM_REG_FREQ_LUT,0,
		QCOM_OSM_REG_PERF_STATE,&required)==EINVAL,
		"zero LUT row size was accepted");
	check(qcom_l3_layout_range(UINT32_MAX,32,QCOM_OSM_REG_PERF_STATE,
		&required)==EOVERFLOW,"overflowing register range was accepted");
	check(qcom_l3_layout_range(0,UINT32_MAX,QCOM_OSM_REG_PERF_STATE,
		&required)==EOVERFLOW,"overflowing LUT stride was accepted");
	check(qcom_l3_lut_parse(lut,ARRAY_SIZE(lut),&states,L3_TEST_XO,L3_TEST_ALT,
		l3_test_read,ram,UINT32_MAX,QCOM_EPSS_LUT_ROW_SIZE)==EOVERFLOW,
		"overflowing LUT offset was accepted");
	check(!qcom_l3_enabled(0)&&qcom_l3_enabled(1),
		"hardware enable bit was decoded incorrectly");

	ram->regs[QCOM_L3_REG_ENABLE/sizeof(uint32_t)]=1;
	l3_test_row(ram,QCOM_OSM_REG_FREQ_LUT,0,(1U<<30)|10U);
	l3_test_row(ram,QCOM_OSM_REG_FREQ_LUT,QCOM_OSM_LUT_ROW_SIZE,(1U<<30)|20U);
	l3_test_row(ram,QCOM_OSM_REG_FREQ_LUT,2*QCOM_OSM_LUT_ROW_SIZE,0);
	l3_test_row(ram,QCOM_OSM_REG_FREQ_LUT,3*QCOM_OSM_LUT_ROW_SIZE,0);
	r=qcom_l3_lut_parse(lut,ARRAY_SIZE(lut),&states,L3_TEST_XO,L3_TEST_ALT,
		l3_test_read,ram,QCOM_OSM_REG_FREQ_LUT,QCOM_OSM_LUT_ROW_SIZE);
	check(r==0&&states==3,"RAM LUT did not stop at the duplicate row");
	check(lut[0]==10*L3_TEST_XO&&lut[1]==20*L3_TEST_XO&&lut[2]==L3_TEST_ALT,
		"XO multiplier or alternate-clock fallback is wrong");

	check(qcom_l3_state_for(lut,states,8,1000000U)==0,
		"lowest peak did not select state zero");
	check(qcom_l3_state_for(lut,states,8,2000000U)==1,
		"minimum satisfying state was not selected");
	check(qcom_l3_state_for(lut,states,8,5000000U)==2,
		"out-of-range peak did not clamp to the highest state");

	peaks[0]=5000000U;
	peaks[1]=2000000U;
	peaks[2]=1000000U;
	check(qcom_l3_peak_max(peaks,3)==5000000U,
		"multiple consumers did not take the maximum peak");
	check(qcom_l3_state_for(lut,states,8,qcom_l3_peak_max(peaks,2))==2&&
		qcom_l3_state_for(lut,states,8,qcom_l3_peak_max(peaks+1,1))==1,
		"release did not fall back to the remaining peak");

	memzero(ram->regs,sizeof(ram->regs));
	for(size_t i=0;i<QCOM_L3_LUT_MAX_ENTRIES;i++)
		l3_test_row(ram,QCOM_EPSS_REG_FREQ_LUT,i*QCOM_EPSS_LUT_ROW_SIZE,
			(1U<<30)|(uint32_t)(i+1U));
	r=qcom_l3_lut_parse(lut,ARRAY_SIZE(lut),&states,L3_TEST_XO,L3_TEST_ALT,
		l3_test_read,ram,QCOM_EPSS_REG_FREQ_LUT,QCOM_EPSS_LUT_ROW_SIZE);
	check(r==0&&states==QCOM_L3_LUT_MAX_ENTRIES,
		"LUT parser accepted more than forty entries");

	memzero(ram->regs,sizeof(ram->regs));
	l3_test_row(ram,QCOM_EPSS_REG_FREQ_LUT,0,(2U<<30)|255U);
	check(qcom_l3_lut_parse(lut,ARRAY_SIZE(lut),&states,UINT64_MAX,L3_TEST_ALT,
		l3_test_read,ram,QCOM_EPSS_REG_FREQ_LUT,QCOM_EPSS_LUT_ROW_SIZE)==EOVERFLOW,
		"overflowing XO multiplier was accepted");
	#undef check
	free(ram);
	log_info("=== Qualcomm interconnect L3 self test: %u passed, %u failed ===",
		passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_icc_l3,"qcom-icc-l3",
	"Qualcomm OSM/EPSS L3 LUT and performance-state self test",
	qcom_icc_l3_selftest,SELFTEST_DEFAULT);

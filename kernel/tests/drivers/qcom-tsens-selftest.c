// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#undef TAG
#define TAG "qcom-tsens-test"
#include"../../drivers/thermal/qcom-tsens-v2/tsens.h"

#define TEST_TM_SIZE 0x140U
#define TEST_UPLOW_MASK 0x0010U
#define TEST_UPLOW_THRESHOLD(id) (0x0020U+(id)*4U)
#define TEST_THRESHOLD_SHIFT 12U
#define TEST_THRESHOLD_MASK 0x0fffU
#define TEST_UP_MASK(id) (1U<<(16U+(id)))

static uint32_t registers[TEST_TM_SIZE/4U];
static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

/* The threshold the hardware was armed with, in deci-degrees, or INT_MIN when the call failed. */
static int armed_threshold(qcom_tsens*tsens,unsigned channel,int millidegrees){
	int32_t value;
	memset(registers,0,sizeof(registers));
	registers[TEST_UPLOW_MASK/4U]=UINT32_MAX;
	if(tsens_thermal_ops.set_high_trip(&tsens->thermal,channel,millidegrees)!=0)return INT_MIN;
	value=(int32_t)((registers[TEST_UPLOW_THRESHOLD(channel)/4U]>>TEST_THRESHOLD_SHIFT)&TEST_THRESHOLD_MASK);
	if(value&0x800)value-=0x1000;
	return value;
}

static int qcom_tsens_test(void){
	static qcom_tsens tsens;
	passed=failed=0;
	memzero(&tsens,sizeof(tsens));
	spinlock_init(&tsens.lock);
	tsens.tm=(uint8_t*)registers;
	tsens.tm_size=sizeof(registers);
	tsens.sensor_base=0;
	tsens.sensors=2;
	tsens.thermal.private=&tsens;
	tsens.variant=&tsens_v2_generic;
	check(armed_threshold(&tsens,1,85000)==850,"a trip inside the range arms its own threshold");
	check((registers[TEST_UPLOW_MASK/4U]&TEST_UP_MASK(1))==0&&(registers[TEST_UPLOW_MASK/4U]&TEST_UP_MASK(0)),
		"arming a threshold unmasks only its own channel");
	check(armed_threshold(&tsens,0,tsens_v2_generic.trip_max)==tsens_v2_generic.trip_max/100,
		"the highest trip the hardware holds is armed as is");
	check(armed_threshold(&tsens,0,125000)==tsens_v2_generic.trip_max/100,
		"a trip above the hardware range arms the highest threshold instead of failing");
	check(armed_threshold(&tsens,0,INT_MAX)==tsens_v2_generic.trip_max/100,
		"an unbounded trip arms the highest threshold");
	check(armed_threshold(&tsens,0,-50000)==tsens_v2_generic.trip_min/100,
		"a trip below the hardware range arms the lowest threshold");
	tsens.variant=&tsens_v2_ipq8074;
	check(armed_threshold(&tsens,0,250000)==tsens_v2_ipq8074.trip_max/100,
		"the range is the one of the variant");
	check(tsens_thermal_ops.set_high_trip(&tsens.thermal,2,85000)==EINVAL,
		"a channel the controller does not own is still rejected");
	log_debug("Qualcomm TSENS trips: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	qcom_tsens,"qcom-tsens",
	"Qualcomm TSENS trip thresholds",
	qcom_tsens_test,SELFTEST_DEFAULT
);

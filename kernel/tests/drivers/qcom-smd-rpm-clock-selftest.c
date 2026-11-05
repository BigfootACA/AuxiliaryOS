/* SPDX-License-Identifier: GPL-2.0-only */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include"../../drivers/soc/clock/qcom/qcom-smd-rpm-clock/qcom-smd-rpm-clock.h"
#include<dt-bindings/clock/qcom,rpmcc.h>
#include<kernel/tests/selftest.h>

static const qcom_rpm_clock_desc*rpm_clock(unsigned id){
	for(size_t i=0;i<QCOM_RPM_CLOCK_COUNT;i++)
		if(qcom_rpm_msm8916_clocks[i].clock_id==id)return &qcom_rpm_msm8916_clocks[i];
	return NULL;
}

static int qcom_smd_rpm_clock_selftest(void){
	static const uint16_t ids[]={
		RPM_SMD_XO_CLK_SRC,RPM_SMD_XO_A_CLK_SRC,RPM_SMD_QDSS_CLK,
		RPM_SMD_QDSS_A_CLK,RPM_SMD_BB_CLK1,RPM_SMD_BB_CLK1_A,
		RPM_SMD_BB_CLK2,RPM_SMD_BB_CLK2_A,RPM_SMD_RF_CLK1,
		RPM_SMD_RF_CLK1_A,RPM_SMD_RF_CLK2,RPM_SMD_RF_CLK2_A,
		RPM_SMD_BB_CLK1_PIN,RPM_SMD_BB_CLK1_A_PIN,
		RPM_SMD_BB_CLK2_PIN,RPM_SMD_BB_CLK2_A_PIN,
		RPM_SMD_RF_CLK1_PIN,RPM_SMD_RF_CLK1_A_PIN,
		RPM_SMD_RF_CLK2_PIN,RPM_SMD_RF_CLK2_A_PIN,
	};
	const qcom_rpm_clock_desc*xo,*xo_a,*qdss,*bb,*rf,*pin;
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){passed++;log_debug("pass: %s",w);} \
		else{failed++;log_error("FAIL: %s",w);} \
	}while(0)
	check(QCOM_RPM_CLOCK_COUNT==ARRAY_SIZE(ids),"cover the MSM8916 RPM clock ids");
	for(size_t i=0;i<ARRAY_SIZE(ids);i++)
		check(i<QCOM_RPM_CLOCK_COUNT&&
			qcom_rpm_msm8916_clocks[i].clock_id==ids[i],
			"keep the RPM clock ids in binding order");
	xo=rpm_clock(RPM_SMD_XO_CLK_SRC);
	xo_a=rpm_clock(RPM_SMD_XO_A_CLK_SRC);
	qdss=rpm_clock(RPM_SMD_QDSS_CLK);
	bb=rpm_clock(RPM_SMD_BB_CLK1);
	rf=rpm_clock(RPM_SMD_RF_CLK2);
	pin=rpm_clock(RPM_SMD_BB_CLK1_PIN);
	check(xo&&xo->branch&&xo->resource_type==RPM_CLK_RES_MISC&&
		xo->resource_id==0&&xo->key==RPM_CLK_KEY_ENABLE&&
		xo->rate==19200000U,
		"describe the XO branch on the MISC resource");
	check(xo&&xo->no_handoff&&xo->critical&&xo_a&&
		xo_a->no_handoff&&xo_a->critical,
		"keep XO branches critical and outside the RPM handoff list");
	check(!rpm_clock(RPM_SMD_PCNOC_CLK)&&!rpm_clock(RPM_SMD_SNOC_CLK)&&
		!rpm_clock(RPM_SMD_BIMC_CLK),
		"leave PCNOC, SNOC and BIMC clocks to ICC");
	check(qdss&&!qdss->branch&&qdss->resource_type==RPM_CLK_RES_MISC&&
		qdss->resource_id==1&&qdss->key==RPM_CLK_KEY_STATE&&
		qdss->rate==(uint32_t)INT_MAX,
		"describe QDSS with the RPM state key");
	check(bb&&bb->branch&&bb->resource_type==RPM_CLK_RES_BUF_A&&
		bb->resource_id==1&&bb->key==RPM_CLK_KEY_SOFTWARE_ENABLE&&
		rf&&rf->branch&&rf->resource_type==RPM_CLK_RES_BUF_A&&
		rf->resource_id==5&&rf->key==RPM_CLK_KEY_SOFTWARE_ENABLE,
		"map the BB and RF clock buffers");
	check(pin&&pin->branch&&pin->resource_type==RPM_CLK_RES_BUF_A&&
		pin->resource_id==1&&pin->key==RPM_CLK_KEY_PIN,
		"map the BB pin-control buffer");
	for(size_t i=0;i<QCOM_RPM_CLOCK_COUNT;i++){
		const qcom_rpm_clock_desc*clock=&qcom_rpm_msm8916_clocks[i];
		check(clock->name&&*clock->name,"name every RPM clock");
		if(clock->peer>=0){
			const qcom_rpm_clock_desc*peer=rpm_clock((uint16_t)clock->peer);
			check(peer&&peer->peer==(int16_t)clock->clock_id,
				"pair every RPM active/sleep clock");
		}
	}
	check(qcom_rpm_clock_khz(19200000U)==19200U&&
		qcom_rpm_clock_khz(999U)==1U&&
		qcom_rpm_clock_khz(1000U)==1U&&
		qcom_rpm_clock_khz(0U)==0U,
		"convert RPM rates from Hz to kHz");
	const driver*drv=driver_find_by_compatible(
		"qcom,rpmcc-msm8916",sizeof("qcom,rpmcc-msm8916")-1,NULL
	);
	device dev={0};
	if(drv)dev.data=zalloc(drv->data_size);
	check(drv&&dev.data&&drv->probe(&dev)==EPROBE_DEFER,
		"defer the clock probe until its asynchronous RPM transport exists");
	free(dev.data);
	log_info("=== Qualcomm MSM8916 RPM clock self test: %u passed, %u failed ===",
		passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_smd_rpm_clock,"qcom-smd-rpm-clock",
	"Qualcomm MSM8916 RPM clock data self test",qcom_smd_rpm_clock_selftest,
	SELFTEST_DEFAULT);

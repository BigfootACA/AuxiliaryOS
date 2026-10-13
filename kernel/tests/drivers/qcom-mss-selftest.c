/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm SDM845 modem boot-state-machine self test. */

#include"../../drivers/remoteproc/qcom-q6v5-mss/qcom-q6v5-mss.h"
#include<kernel/tests/selftest.h>

static int qcom_mss_selftest(void){
	uint32_t qdsp[(QDSP6SS_BOOT_CMD+sizeof(uint32_t))/sizeof(uint32_t)]={0};
	uint32_t rmb[(RMB_MBA_MSS_STATUS+sizeof(uint32_t))/sizeof(uint32_t)]={0};
	const qcom_mss_desc desc={
		.version=MSS_SDM845,
		.downstream=true,
	};
	qcom_mss mss={
		.desc=&desc,
		.qdsp6=(uint8_t*)qdsp,
		.qdsp6_size=sizeof(qdsp),
		.rmb=(uint8_t*)rmb,
		.rmb_size=sizeof(rmb),
	};
	int r;
	rmb[RMB_MBA_MSS_STATUS/sizeof(uint32_t)]=BIT(0);
	rmb[RMB_PBL_STATUS_REG/sizeof(uint32_t)]=RMB_PBL_SUCCESS;
	if((r=mss_boot_fsm(&mss))!=0)return r;
	if(!(qdsp[QDSP6SS_SLEEP/sizeof(uint32_t)]&Q6SS_CBCR_CLKEN))return EIO;
	if(qdsp[QDSP6SS_BOOT_CORE_START/sizeof(uint32_t)]!=1U)return EIO;
	if(qdsp[QDSP6SS_BOOT_CMD/sizeof(uint32_t)]!=1U)return EIO;
	return 0;
}

REGISTER_DRIVER_SELFTEST(qcom_mss,"qcom-mss","Qualcomm SDM845 MSS boot FSM self test",qcom_mss_selftest,SELFTEST_DEFAULT);

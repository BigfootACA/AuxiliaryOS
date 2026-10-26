/* SPDX-License-Identifier: GPL-2.0-only */

#include<kernel/soc/qcom/scm.h>
#include<smccc.h>

int qcom_scm_gpu_init_regs(uint32_t gpu_req){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_GPU,
		.cmd=QCOM_SCM_GPU_INIT_REGS,
		.arginfo=QCOM_SCM_ARGS(1),
		.args={gpu_req},
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	return qcom_scm_call(&desc,NULL);
}

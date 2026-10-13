/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include"scm-endian.h"
#include<errno.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<smccc.h>

bool qcom_scm_lmh_dcvsh_available(void){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	bool available;
	if(!scm)return false;
	available=qcom_scm_is_call_available_state(scm,QCOM_SCM_SVC_LMH,QCOM_SCM_LMH_LIMIT_DCVSH);
	qcom_scm_state_release(scm);
	return available;
}

int qcom_scm_lmh_profile_change(uint32_t profile_id){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_LMH,
		.cmd=QCOM_SCM_LMH_LIMIT_PROFILE_CHANGE,
		.arginfo=QCOM_SCM_ARGS(1,QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	desc.args[0]=profile_id;
	r=qcom_scm_call_state(scm,&desc,NULL,false,true);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_lmh_dcvsh(uint32_t payload_fn,uint32_t payload_reg,uint32_t payload_val,uint64_t limit_node,uint32_t node_id,uint64_t version){
	enum{
		LMH_PAYLOAD_WORDS=5,
		LMH_PAYLOAD_SIZE=LMH_PAYLOAD_WORDS*sizeof(uint32_t),
	};
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_LMH,
		.cmd=QCOM_SCM_LMH_LIMIT_DCVSH,
		.arginfo=QCOM_SCM_ARGS(5,QCOM_SCM_RO,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL,QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	dma_addr_t payload_dma=UINT64_MAX;
	uint32_t*payload;
	int r;
	if(!scm)return EPROBE_DEFER;
	if(
		(scm->convention==QCOM_SCM_CONVENTION_ARM_32||scm->convention==QCOM_SCM_CONVENTION_LEGACY)&&
		(limit_node>UINT32_MAX||version>UINT32_MAX)
	){
		r=ERANGE;
		goto release;
	}
	payload=dma_alloc_coherent(scm->dev,LMH_PAYLOAD_SIZE,&payload_dma);
	if(!payload){
		r=errno?:ENOMEM;
		goto release;
	}
	if(
		(scm->convention==QCOM_SCM_CONVENTION_ARM_32||scm->convention==QCOM_SCM_CONVENTION_LEGACY)&&
		(payload_dma>UINT32_MAX||LMH_PAYLOAD_SIZE-1U>UINT32_MAX-payload_dma)
	){
		r=ERANGE;
		goto free_payload;
	}
	payload[0]=qcom_scm_cpu_to_le32(payload_fn);
	payload[1]=qcom_scm_cpu_to_le32(0);
	payload[2]=qcom_scm_cpu_to_le32(payload_reg);
	payload[3]=qcom_scm_cpu_to_le32(1);
	payload[4]=qcom_scm_cpu_to_le32(payload_val);
	dma_sync_single_for_device(scm->dev,payload_dma,LMH_PAYLOAD_SIZE,DMA_TO_DEVICE);
	desc.args[0]=payload_dma;
	desc.args[1]=LMH_PAYLOAD_SIZE;
	desc.args[2]=limit_node;
	desc.args[3]=node_id;
	desc.args[4]=version;
	r=qcom_scm_call_state(scm,&desc,NULL,false,true);
free_payload:
	dma_free_coherent(scm->dev,LMH_PAYLOAD_SIZE,payload,payload_dma);
release:
	qcom_scm_state_release(scm);
	return r;
}

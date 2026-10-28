/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<smccc.h>

#define QCOM_SCM_QSEECOM_SVC_APP_MGR      1U
#define QCOM_SCM_QSEECOM_SVC_INFO         6U
#define QCOM_SCM_QSEECOM_CMD_INFO_VERSION 3U
#define QCOM_SCM_QSEECOM_CMD_REGISTER_LOG 6U
#define QCOM_SCM_QSEECOM_RESULT_SUCCESS   0U

static mutex qcom_scm_qseecom_lock=mutex_initiator("qseecom-scm");

static int qcom_scm_enable_clocks(qcom_scm_state*scm){
	unsigned enabled=0,index;
	int r;
	for(index=0;index<ARRAY_SIZE(scm->clocks);index++){
		if(!scm->clocks[index])continue;
		if((r=clk_prepare_enable(scm->clocks[index]))!=0)goto fail;
		enabled=index+1U;
	}
	return 0;
fail:
	while(enabled){
		clk*clock=scm->clocks[--enabled];
		if(clock)clk_disable_unprepare(clock);
	}
	return r;
}

static void qcom_scm_disable_clocks(qcom_scm_state*scm){
	for(unsigned index=ARRAY_SIZE(scm->clocks);index>0;index--)
		if(scm->clocks[index-1U])clk_disable_unprepare(scm->clocks[index-1U]);
}

static int qcom_scm_bw_enable(qcom_scm_state*scm){
	int r;
	if(!scm->path)return 0;
	if((r=mutex_lock(&scm->bw_lock))!=0)return r;
	if(unlikely(scm->bw_users==UINT_MAX))r=EOVERFLOW;
	else{
		if(!scm->bw_users)r=icc_set_bw(scm->path,0,UINT_MAX);
		else r=0;
		if(!r)scm->bw_users++;
	}
	mutex_unlock(&scm->bw_lock);
	return r;
}

static void qcom_scm_bw_disable(qcom_scm_state*scm){
	int r;
	if(!scm->path)return;
	if((r=mutex_lock_uninterruptible(&scm->bw_lock))!=0){
		dev_error(scm->dev,"failed to lock SCM interconnect vote: %s",strerror(r));
		return;
	}
	if(unlikely(!scm->bw_users))WARN_ON(true);
	else if(!--scm->bw_users&&(r=icc_set_bw(scm->path,0,0))!=0)
		dev_error(scm->dev,"failed to clear SCM interconnect vote: %s",strerror(r));
	mutex_unlock(&scm->bw_lock);
}

int qcom_scm_call_state_with_transport(
	qcom_scm_state*scm,const qcom_scm_desc*desc,qcom_scm_res*res,
	bool atomic,bool clocks,const qcom_scm_test_transport*transport
){
	int r;
	if(unlikely(!scm||!desc))return EINVAL;
	if(!atomic&&(r=qcom_scm_bw_enable(scm))!=0)return r;
	if(clocks&&(r=qcom_scm_enable_clocks(scm))!=0)goto disable_bw;
	switch(scm->convention){
		case QCOM_SCM_CONVENTION_ARM_32:
		case QCOM_SCM_CONVENTION_ARM_64:
			r=qcom_scm_smc_call_with_transport(scm->dev,desc,
				scm->convention,res,atomic,transport);
		break;
		case QCOM_SCM_CONVENTION_LEGACY:
			r=qcom_scm_legacy_call_with_transport(scm->dev,desc,res,atomic,transport);
		break;
		default:r=EINVAL;break;
	}
	if(clocks)qcom_scm_disable_clocks(scm);
disable_bw:
	if(!atomic)qcom_scm_bw_disable(scm);
	return r;
}

int qcom_scm_call_state(qcom_scm_state*scm,const qcom_scm_desc*desc,qcom_scm_res*res,bool atomic,bool clocks){
	return qcom_scm_call_state_with_transport(scm,desc,res,atomic,clocks,NULL);
}

int qcom_scm_call(const qcom_scm_desc*desc,qcom_scm_res*res){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_call_state(scm,desc,res,false,true);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_call_atomic(const qcom_scm_desc*desc,qcom_scm_res*res){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_call_state(scm,desc,res,true,false);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_call_atomic_early(const qcom_scm_desc*desc,qcom_scm_res*res){
	qcom_scm_desc probe={
		.svc=QCOM_SCM_SVC_INFO,
		.cmd=QCOM_SCM_INFO_IS_CALL_AVAIL,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	static const qcom_scm_convention candidates[]={
#if defined(__aarch64__)
		QCOM_SCM_CONVENTION_ARM_64,
#endif
		QCOM_SCM_CONVENTION_ARM_32,
	};
	int r;
	if(unlikely(!desc))return EINVAL;
	if(scm){
		r=qcom_scm_call_state(scm,desc,res,true,false);
		qcom_scm_state_release(scm);
		return r;
	}
	probe.args[0]=QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_INFO,QCOM_SCM_INFO_IS_CALL_AVAIL)|
		((uint64_t)ARM_SMCCC_OWNER_SIP<<ARM_SMCCC_OWNER_SHIFT);
	for(unsigned index=0;index<ARRAY_SIZE(candidates);index++){
		memzero(&result,sizeof(result));
		r=qcom_scm_smc_call(NULL,&probe,candidates[index],&result,true);
		if(!r&&result.result[0]==1U)
			return qcom_scm_smc_call(NULL,desc,candidates[index],res,true);
	}
	return qcom_scm_legacy_call(NULL,desc,res,true);
}

int qcom_scm_result_status(uint64_t result){
	int32_t status=(int32_t)result;
	int64_t error;
	if(!status)return 0;
	if(status>0)return EIO;
	error=-(int64_t)status;
	return error<=INT_MAX?(int)error:EIO;
}

int qcom_scm_probe_convention_with_transport(
	qcom_scm_state*scm,const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_INFO,
		.cmd=QCOM_SCM_INFO_IS_CALL_AVAIL,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	static const qcom_scm_convention candidates[]={
#if defined(__aarch64__)
		QCOM_SCM_CONVENTION_ARM_64,
#endif
		QCOM_SCM_CONVENTION_ARM_32,
	};
	int r;
	desc.args[0]=QCOM_SCM_SMC_FNID(QCOM_SCM_SVC_INFO,QCOM_SCM_INFO_IS_CALL_AVAIL)|((uint64_t)ARM_SMCCC_OWNER_SIP<<ARM_SMCCC_OWNER_SHIFT);
	for(unsigned index=0;index<ARRAY_SIZE(candidates);index++){
		memzero(&result,sizeof(result));
		r=qcom_scm_smc_call_with_transport(scm->dev,&desc,candidates[index],
			&result,true,transport);
		if(!r&&result.result[0]==1U){
			scm->convention=candidates[index];
			return 0;
		}
	}
#if defined(__aarch64__)
	/* Affected SC7180 firmware lacks the availability query but is ARM64. */
	if(of_is_compatible(&scm->dev->of,"qcom,scm-sc7180")){
		scm->convention=QCOM_SCM_CONVENTION_ARM_64;
		return 0;
	}
#endif
	scm->convention=QCOM_SCM_CONVENTION_LEGACY;
	return 0;
}

int qcom_scm_probe_convention(qcom_scm_state*scm){
	return qcom_scm_probe_convention_with_transport(scm,NULL);
}

bool qcom_scm_is_call_available_state_with_transport(
	qcom_scm_state*scm,uint32_t service,uint32_t command,
	const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_INFO,
		.cmd=QCOM_SCM_INFO_IS_CALL_AVAIL,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	if(scm->convention==QCOM_SCM_CONVENTION_LEGACY)desc.args[0]=QCOM_SCM_LEGACY_FNID(service,command);
	else desc.args[0]=QCOM_SCM_SMC_FNID(service,command)|((uint64_t)ARM_SMCCC_OWNER_SIP<<ARM_SMCCC_OWNER_SHIFT);
	r=qcom_scm_call_state_with_transport(scm,&desc,&result,false,true,transport);
	return !r&&result.result[0]!=0;
}

bool qcom_scm_is_call_available_state(qcom_scm_state*scm,uint32_t service,uint32_t command){
	return qcom_scm_is_call_available_state_with_transport(scm,service,command,NULL);
}

bool qcom_scm_is_call_available(uint32_t service,uint32_t command){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	bool available;
	if(!scm)return false;
	available=qcom_scm_is_call_available_state(scm,service,command);
	qcom_scm_state_release(scm);
	return available;
}

static int qcom_scm_qseecom_call(const qcom_scm_desc*desc,qcom_scm_res*res){
	int r;
	if(unlikely(!desc||!res))return EINVAL;
	if((r=mutex_lock(&qcom_scm_qseecom_lock))!=0)return r;
	r=qcom_scm_call(desc,res);
	mutex_unlock(&qcom_scm_qseecom_lock);
	return r;
}

int qcom_scm_qseecom_get_feature_version(uint32_t feature,uint64_t*version){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_QSEECOM_SVC_INFO,
		.cmd=QCOM_SCM_QSEECOM_CMD_INFO_VERSION,
		.arginfo=QCOM_SCM_ARGS(1,QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	if(unlikely(!version))return EINVAL;
	desc.args[0]=feature;
	if((r=qcom_scm_qseecom_call(&desc,&result))!=0)return r;
	*version=result.result[0];
	return 0;
}

int qcom_scm_qseecom_register_log_buf(uint64_t address,size_t size){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_QSEECOM_SVC_APP_MGR,
		.cmd=QCOM_SCM_QSEECOM_CMD_REGISTER_LOG,
		.arginfo=QCOM_SCM_ARGS(2,QCOM_SCM_RW,QCOM_SCM_VAL),
		.owner=ARM_SMCCC_OWNER_TRUSTED_OS,
	};
	qcom_scm_res result={0};
	int r;
	if(unlikely(!address||!size||address>UINT64_MAX-(size-1U)))return EINVAL;
	desc.args[0]=address;
	desc.args[1]=size;
	if((r=qcom_scm_qseecom_call(&desc,&result))!=0)return r;
	return result.result[0]==QCOM_SCM_QSEECOM_RESULT_SUCCESS?0:EIO;
}

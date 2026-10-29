/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include<errno.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<kernel/core/of.h>
#include<kernel/core/panic.h>
#include<smccc.h>

#define QCOM_SCM_DLOAD_MASK 0x30U

int qcom_scm_find_dload_address(qcom_scm_state*scm){
	of_phandle_args args;
	uint64_t base,size;
	uint32_t offset;
	int r;
	r=of_parse_phandle_with_fixed_args(&scm->dev->of,"qcom,dload-mode",1,0,&args);
	if(r==ENOENT)return 0;
	if(r)return r;
	offset=args.args[0];
	if(!of_get_reg(&args.node,0,&base,&size))return ENODEV;
	if(size<sizeof(uint32_t)||offset>size-sizeof(uint32_t)||base>UINT64_MAX-offset)return ERANGE;
	scm->dload_address=base+offset;
	return 0;
}

static int qcom_scm_io_readl_state(qcom_scm_state*scm,uint64_t address,uint32_t*value){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_IO,
		.cmd=QCOM_SCM_IO_READ,
		.arginfo=QCOM_SCM_ARGS(1),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	if(unlikely(!value))return EINVAL;
	desc.args[0]=address;
	if((r=qcom_scm_call_state(scm,&desc,&result,true,false))!=0)return r;
	*value=(uint32_t)result.result[0];
	return 0;
}

int qcom_scm_io_readl(uint64_t address,uint32_t*value){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_io_readl_state(scm,address,value);
	qcom_scm_state_release(scm);
	return r;
}

static int qcom_scm_io_writel_state(qcom_scm_state*scm,uint64_t address,uint32_t value){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_IO,
		.cmd=QCOM_SCM_IO_WRITE,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	desc.args[0]=address;
	desc.args[1]=value;
	return qcom_scm_call_state(scm,&desc,NULL,true,false);
}

int qcom_scm_io_writel(uint64_t address,uint32_t value){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_io_writel_state(scm,address,value);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_set_download_mode_state(qcom_scm_state*scm,bool enable){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_BOOT,
		.cmd=QCOM_SCM_BOOT_SET_DLOAD_MODE,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	uint32_t old,value;
	int r;
	if(!scm)return EINVAL;
	if(!scm->dload_service_available){
		if(enable)r=ENOTSUP;
		else{
			log_info("download mode is already disabled without SCM");
			r=0;
		}
		goto out;
	}
	if(scm->dload_address){
		if((r=qcom_scm_io_readl_state(scm,scm->dload_address,&old))!=0)goto out;
		value=(old&~QCOM_SCM_DLOAD_MASK)|(enable?(1U<<4):0U);
		r=qcom_scm_io_writel_state(scm,scm->dload_address,value);
		goto out;
	}
	desc.args[0]=enable?(1U<<4):0U;
	desc.args[1]=0;
	r=qcom_scm_call_state(scm,&desc,NULL,true,false);
out:
	return r;
}

int qcom_scm_set_download_mode(bool enable){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_set_download_mode_state(scm,enable);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_disable_sdi(void){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_BOOT,
		.cmd=QCOM_SCM_BOOT_SDI_CONFIG,
		.arginfo=QCOM_SCM_ARGS(2),
		.args={1,0},
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r=qcom_scm_call(&desc,&result);
	if(r)return r;
	return qcom_scm_result_status(result.result[0]);
}

static int qcom_scm_power_call(uint32_t command){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PWR,
		.cmd=command,
		.arginfo=QCOM_SCM_ARGS(1),
		.args={0},
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	r=qcom_scm_call_atomic(&desc,&result);
	if(r)return r;
	return qcom_scm_result_status(result.result[0]);
}

int qcom_scm_disable_pmic_arbiter(void){
	return qcom_scm_power_call(QCOM_SCM_PWR_DISABLE_PMIC_ARBITER);
}

int qcom_scm_deassert_ps_hold(void){
	return qcom_scm_power_call(QCOM_SCM_PWR_DEASSERT_PS_HOLD);
}

/* Preserve the selected download mode on panic; clear it on orderly reboot. */
void qcom_scm_reboot(kern_reboot_notify_data*data){
	(void)data;
	if(kern_panic_in_progress())return;
	(void)qcom_scm_set_download_mode(false);
}

int qcom_scm_set_remote_state(uint32_t state,uint32_t id){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_BOOT,
		.cmd=QCOM_SCM_BOOT_SET_REMOTE_STATE,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	int r;
	desc.args[0]=state;
	desc.args[1]=id;
	r=qcom_scm_call(&desc,&result);
	if(r)return r;
	return qcom_scm_result_status(result.result[0]);
}

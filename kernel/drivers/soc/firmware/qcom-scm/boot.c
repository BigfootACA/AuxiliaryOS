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
#include<kernel/core/of.h>
#include<kernel/core/panic.h>
#include<kernel/soc/cpu.h>
#include<smccc.h>

#define QCOM_SCM_COLD_BOOT_BITS {0U,BIT(0),BIT(3),BIT(5)}
#define QCOM_SCM_WARM_BOOT_BITS {BIT(2),BIT(1),BIT(4),BIT(6)}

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

static int qcom_scm_io_readl_state_with_transport(
	qcom_scm_state*scm,uint64_t address,uint32_t*value,
	const qcom_scm_test_transport*transport
){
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
	if((r=qcom_scm_call_state_with_transport(scm,&desc,&result,true,false,transport))!=0)return r;
	*value=(uint32_t)result.result[0];
	return 0;
}

static int qcom_scm_io_readl_state(qcom_scm_state*scm,uint64_t address,uint32_t*value){
	return qcom_scm_io_readl_state_with_transport(scm,address,value,NULL);
}

int qcom_scm_io_readl(uint64_t address,uint32_t*value){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_io_readl_state(scm,address,value);
	qcom_scm_state_release(scm);
	return r;
}

static int qcom_scm_io_writel_state_with_transport(
	qcom_scm_state*scm,uint64_t address,uint32_t value,
	const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_IO,
		.cmd=QCOM_SCM_IO_WRITE,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	desc.args[0]=address;
	desc.args[1]=value;
	return qcom_scm_call_state_with_transport(scm,&desc,NULL,true,false,transport);
}

static int qcom_scm_io_writel_state(qcom_scm_state*scm,uint64_t address,uint32_t value){
	return qcom_scm_io_writel_state_with_transport(scm,address,value,NULL);
}

int qcom_scm_io_writel(uint64_t address,uint32_t value){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_io_writel_state(scm,address,value);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_set_download_mode_state_with_transport(
	qcom_scm_state*scm,uint32_t mode,const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_BOOT,
		.cmd=QCOM_SCM_BOOT_SET_DLOAD_MODE,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	uint32_t old,value;
	int r;
	if(!scm)return EINVAL;
	if(scm->dload_address){
		if((r=qcom_scm_io_readl_state_with_transport(scm,scm->dload_address,&old,transport))!=0)goto out;
		value=(old&~QCOM_SCM_DLOAD_MASK)|((mode<<4)&QCOM_SCM_DLOAD_MASK);
		r=qcom_scm_io_writel_state_with_transport(scm,scm->dload_address,value,transport);
		goto out;
	}
	if(scm->dload_service_available){
		desc.args[0]=QCOM_SCM_BOOT_SET_DLOAD_MODE;
		desc.args[1]=mode?QCOM_SCM_BOOT_SET_DLOAD_MODE:0;
		r=qcom_scm_call_state_with_transport(scm,&desc,NULL,true,false,transport);
	}else{
		if(mode&&scm->dev)dev_error(scm->dev,"No available mechanism for setting download mode\n");
		r=0;
	}
out:
	return r;
}

int qcom_scm_set_download_mode_state(qcom_scm_state*scm,uint32_t mode){
	return qcom_scm_set_download_mode_state_with_transport(scm,mode,NULL);
}

int qcom_scm_set_download_mode(uint32_t mode){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_set_download_mode_state(scm,mode);
	qcom_scm_state_release(scm);
	return r;
}

static int qcom_scm_set_boot_addr_mc_state_with_transport(
	qcom_scm_state*scm,uint64_t entry,uint32_t flags,
	const qcom_scm_test_transport*transport
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_BOOT,
		.cmd=QCOM_SCM_BOOT_SET_ADDR_MC,
		.arginfo=QCOM_SCM_ARGS(6),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	if(unlikely(!scm))return EINVAL;
	if(scm->convention==QCOM_SCM_CONVENTION_LEGACY)return EOPNOTSUPP;
	desc.args[0]=entry;
	/* Apply the address to every CPU at every affinity level. */
	desc.args[1]=UINT64_MAX;
	desc.args[2]=UINT64_MAX;
	desc.args[3]=UINT64_MAX;
	desc.args[4]=UINT64_MAX;
	desc.args[5]=flags;
	return qcom_scm_call_state_with_transport(scm,&desc,NULL,false,true,transport);
}

static int qcom_scm_set_boot_addr_call_state_with_transport(
	qcom_scm_state*scm,uint64_t entry,uint32_t cpu_mask,uint32_t flags,
	const qcom_scm_test_transport*transport
){
	static const uint8_t cold_bits[QCOM_SCM_BOOT_MAX_CPUS]=QCOM_SCM_COLD_BOOT_BITS;
	static const uint8_t warm_bits[QCOM_SCM_BOOT_MAX_CPUS]=QCOM_SCM_WARM_BOOT_BITS;
	const uint8_t*bits=flags==QCOM_SCM_BOOT_MC_FLAG_COLDBOOT?cold_bits:warm_bits;
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_BOOT,
		.cmd=QCOM_SCM_BOOT_SET_ADDR,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	uint32_t cpu_flags=0;
	int r;
	if(unlikely(!scm))return EINVAL;
	if(unlikely(cpu_mask&~(BIT(QCOM_SCM_BOOT_MAX_CPUS)-1U)))return EINVAL;
	for(unsigned cpu=0;cpu<QCOM_SCM_BOOT_MAX_CPUS;cpu++)
		if(cpu_mask&BIT(cpu))cpu_flags|=bits[cpu];
	desc.args[0]=cpu_flags;
	desc.args[1]=entry;
	r=qcom_scm_set_boot_addr_mc_state_with_transport(scm,entry,flags,transport);
	if(!r)return 0;
	if(r!=ENOTSUP&&r!=EOPNOTSUPP)return r;
	return qcom_scm_call_state_with_transport(scm,&desc,NULL,true,false,transport);
}

int qcom_scm_set_boot_addr_state_with_transport(
	qcom_scm_state*scm,uint64_t entry,uint32_t cpu_mask,uint32_t flags,
	const qcom_scm_test_transport*transport
){
	if(unlikely(!scm||(flags!=QCOM_SCM_BOOT_MC_FLAG_COLDBOOT&&
	   flags!=QCOM_SCM_BOOT_MC_FLAG_WARMBOOT)))return EINVAL;
	return qcom_scm_set_boot_addr_call_state_with_transport(scm,entry,cpu_mask,flags,transport);
}

static uint32_t qcom_scm_boot_cpu_mask(void){
	uint32_t mask=0;
	for(size_t cpu=0;cpu<ARRAYLEN(cpus_virt_map)&&cpu<QCOM_SCM_BOOT_MAX_CPUS;cpu++)
		if(cpus_virt_map[cpu])mask|=BIT(cpu);
	return mask;
}

static int qcom_scm_set_boot_addr(uint64_t entry,uint32_t flags){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int r;
	if(!scm)return EPROBE_DEFER;
	r=qcom_scm_set_boot_addr_state_with_transport(scm,entry,
		qcom_scm_boot_cpu_mask(),flags,NULL);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_set_cold_boot_addr(uint64_t entry){
	return qcom_scm_set_boot_addr(entry,QCOM_SCM_BOOT_MC_FLAG_COLDBOOT);
}

int qcom_scm_set_warm_boot_addr(uint64_t entry){
	return qcom_scm_set_boot_addr(entry,QCOM_SCM_BOOT_MC_FLAG_WARMBOOT);
}

int qcom_scm_disable_sdi_state_with_transport(qcom_scm_state*scm,const qcom_scm_test_transport*transport){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_BOOT,
		.cmd=QCOM_SCM_BOOT_SDI_CONFIG,
		.arginfo=QCOM_SCM_ARGS(2),
		.args={1,0},
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	return qcom_scm_call_state_with_transport(scm,&desc,NULL,true,false,transport);
}

int qcom_scm_disable_sdi(void){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	int result;
	if(!scm)return EPROBE_DEFER;
	result=qcom_scm_disable_sdi_state_with_transport(scm,NULL);
	qcom_scm_state_release(scm);
	return result;
}

int qcom_scm_power_call_state_with_transport(qcom_scm_state*scm,uint32_t command,const qcom_scm_test_transport*transport){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_PWR,
		.cmd=command,
		.arginfo=QCOM_SCM_ARGS(1),
		.args={0},
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	return qcom_scm_call_state_with_transport(scm,&desc,NULL,true,false,transport);
}

static int qcom_scm_power_call(uint32_t command){
	qcom_scm_state*scm=qcom_scm_state_acquire(true);
	if(!scm)return EPROBE_DEFER;
	int r=qcom_scm_power_call_state_with_transport(scm,command,NULL);
	qcom_scm_state_release(scm);
	return r;
}

int qcom_scm_disable_pmic_arbiter(void){
	return qcom_scm_power_call(QCOM_SCM_PWR_DISABLE_PMIC_ARBITER);
}

int qcom_scm_deassert_ps_hold(void){
	return qcom_scm_power_call(QCOM_SCM_PWR_DEASSERT_PS_HOLD);
}

int qcom_scm_parse_download_mode(const char*value,uint32_t*mode){
	bool enabled;
	if(unlikely(!value||!*value||!mode))return EINVAL;
	if(!strcmp(value,"off"))*mode=QCOM_SCM_DLOAD_NODUMP;
	else if(!strcmp(value,"full"))*mode=QCOM_SCM_DLOAD_FULLDUMP;
	else if(!strcmp(value,"mini"))*mode=QCOM_SCM_DLOAD_MINIDUMP;
	else if(!strcmp(value,"full,mini"))*mode=QCOM_SCM_DLOAD_BOTHDUMP;
	else{
		switch(value[0]){
			case 'e':case 'E':case 'y':case 'Y':case 't':case 'T':case '1':
				enabled=true;
			break;
			case 'd':case 'D':case 'n':case 'N':case 'f':case 'F':case '0':
				enabled=false;
			break;
			case 'o':case 'O':
				if(value[1]=='n'||value[1]=='N')enabled=true;
				else if(value[1]=='f'||value[1]=='F')enabled=false;
				else return EINVAL;
			break;
			default:return EINVAL;
		}
		*mode=enabled?QCOM_SCM_DLOAD_FULLDUMP:QCOM_SCM_DLOAD_NODUMP;
	}
	return 0;
}

void qcom_scm_panic_state(qcom_scm_state*scm,const qcom_scm_test_transport*transport){
	if(!scm||!qcom_scm_download_mode)return;
	(void)qcom_scm_set_download_mode_state_with_transport(scm,qcom_scm_download_mode,transport);
}

void qcom_scm_panic(void*data,unsigned event){
	(void)event;
	qcom_scm_panic_state(data,NULL);
}

void qcom_scm_shutdown_state(qcom_scm_state*scm,const qcom_scm_test_transport*transport){
	if(!scm)return;
	(void)qcom_scm_set_download_mode_state_with_transport(scm,QCOM_SCM_DLOAD_NODUMP,transport);
	int r=qcom_scm_disable_sdi_state_with_transport(scm,transport);
	if(scm->dev)dev_debug(scm->dev,"restart SDI disable result %d",r);
}

/* Preserve the selected download mode on panic; clear it on orderly reboot. */
void qcom_scm_reboot(kern_reboot_notify_data*data){
	if(kern_panic_in_progress())return;
	qcom_scm_shutdown_state(data?data->data:NULL,NULL);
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

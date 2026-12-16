/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include<ctype.h>
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/of.h>
#include<kernel/core/panic.h>
#include<kernel/soc/cpu.h>
#include<smccc.h>

#define QCOM_SCM_COLD_BOOT_BITS {0U,BIT(0),BIT(3),BIT(5)}
#define QCOM_SCM_WARM_BOOT_BITS {BIT(2),BIT(1),BIT(4),BIT(6)}

static int qcom_scm_dload_dt_fail(qcom_scm_state*scm,int error){
	scm->dload_address=0;
	scm->dload_dt_error=error;
	return error;
}

static int qcom_scm_find_pshold_dload_address(qcom_scm_state*scm,fdt tree){
	int offset=-1;
	while((offset=fdt_node_offset_by_compatible(tree,offset,"qcom,pshold"))>=0){
		of_node pshold={.fdt=scm->dev->of.fdt,.node=offset};
		uint64_t resource_base,size;
		int index;
		if(!of_is_enabled(&pshold))continue;
		index=fdt_stringlist_search(tree,offset,"reg-names","tcsr-boot-misc-detect");
		if(index<0)continue;
		if(of_address_to_resource(&pshold,(unsigned)index,&resource_base,&size)!=0)
			return qcom_scm_dload_dt_fail(scm,ENODEV);
		if(!resource_base||size<sizeof(uint32_t)||
			resource_base%sizeof(uint32_t)||
			resource_base>UINT64_MAX-(sizeof(uint32_t)-1U))
			return qcom_scm_dload_dt_fail(scm,ERANGE);
		scm->dload_address=resource_base;
		return 0;
	}
	return 0;
}

int qcom_scm_find_dload_address(qcom_scm_state*scm){
	of_phandle_args args;
	fdt tree;
	const void*property;
	uint64_t base,size,start,end,translated_base,translated_end,resource_base;
	uint32_t offset;
	int length,r;
	if(unlikely(!scm||!scm->dev))return EINVAL;
	scm->dload_address=0;
	scm->dload_dt_error=0;
	tree=of_node_get_fdt(&scm->dev->of);
	if(!tree)return 0;
	property=fdt_getprop(tree,scm->dev->of.node,"qcom,dload-mode",&length);
	if(!property&&length==-FDT_ERR_NOTFOUND)
		return qcom_scm_find_pshold_dload_address(scm,tree);
	if(!property||length!=2*(int)sizeof(fdt32_t))
		return qcom_scm_dload_dt_fail(scm,EINVAL);
	r=of_parse_phandle_with_fixed_args(&scm->dev->of,"qcom,dload-mode",1,0,&args);
	if(r!=0)return qcom_scm_dload_dt_fail(scm,r==ENOENT?EINVAL:r);
	if(!of_is_enabled(&args.node))return qcom_scm_dload_dt_fail(scm,ENODEV);
	if(!of_get_reg(&args.node,0,&base,&size))return qcom_scm_dload_dt_fail(scm,ENODEV);
	if(size<sizeof(uint32_t))return qcom_scm_dload_dt_fail(scm,ERANGE);
	offset=args.args[0];
	if(offset%sizeof(uint32_t)||offset>size-sizeof(uint32_t)||
		base>UINT64_MAX-offset)return qcom_scm_dload_dt_fail(scm,ERANGE);
	start=base+offset;
	if(start>UINT64_MAX-(sizeof(uint32_t)-1U))
		return qcom_scm_dload_dt_fail(scm,ERANGE);
	end=start+sizeof(uint32_t)-1U;
	translated_base=start;
	translated_end=end;
	if((r=of_translate_address(&args.node,&translated_base))!=0)
		return qcom_scm_dload_dt_fail(scm,ENODEV);
	if((r=of_translate_address(&args.node,&translated_end))!=0)
		return qcom_scm_dload_dt_fail(scm,ENODEV);
	if(!translated_base||!translated_end||
		translated_base>UINT64_MAX-(sizeof(uint32_t)-1U))
		return qcom_scm_dload_dt_fail(scm,ERANGE);
	if((r=of_address_to_resource(&args.node,0,&resource_base,&size))!=0)
		return qcom_scm_dload_dt_fail(scm,ENODEV);
	if(translated_end!=translated_base+sizeof(uint32_t)-1U||
		translated_base<resource_base||
		translated_base-resource_base>size-sizeof(uint32_t)||
		translated_base%sizeof(uint32_t))return qcom_scm_dload_dt_fail(scm,ERANGE);
	scm->dload_address=translated_base;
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
	qcom_scm_state*scm,uint32_t mode,const qcom_scm_test_transport*transport,
	uint32_t*bits
){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_BOOT,
		.cmd=QCOM_SCM_BOOT_SET_DLOAD_MODE,
		.arginfo=QCOM_SCM_ARGS(2),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	uint32_t old,value,readback;
	int r;
	if(!scm)return EINVAL;
	if(mode>QCOM_SCM_DLOAD_BOTHDUMP)return EINVAL;
	if(bits)*bits=UINT32_MAX;
	if(scm->dload_dt_error)return scm->dload_dt_error;
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(mode)return EPERM;
#endif
	if(scm->dload_address){
		if((r=qcom_scm_io_readl_state_with_transport(scm,scm->dload_address,&old,transport))!=0)goto out;
		value=(old&~QCOM_SCM_DLOAD_MASK)|(mode<<4);
		if((r=qcom_scm_io_writel_state_with_transport(scm,scm->dload_address,value,transport))!=0)goto out;
		r=qcom_scm_io_readl_state_with_transport(scm,scm->dload_address,&readback,transport);
		if(!r){
			if(bits)*bits=readback&QCOM_SCM_DLOAD_MASK;
			if((readback&QCOM_SCM_DLOAD_MASK)!=(value&QCOM_SCM_DLOAD_MASK))r=EIO;
		}
		goto out;
	}
	if(scm->dload_service_available){
		desc.args[0]=QCOM_SCM_BOOT_SET_DLOAD_MODE;
		desc.args[1]=mode?QCOM_SCM_BOOT_SET_DLOAD_MODE:0;
		r=qcom_scm_call_state_with_transport(scm,&desc,NULL,true,false,transport);
	}else{
		if(mode&&scm->dev)dev_error(scm->dev,"No available mechanism for setting download mode\n");
		r=mode?EOPNOTSUPP:0;
	}
out:
	return r;
}

int qcom_scm_set_download_mode_state(qcom_scm_state*scm,uint32_t mode){
	return qcom_scm_set_download_mode_state_with_transport(scm,mode,NULL,NULL);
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
	uint32_t parsed;
	if(unlikely(!value||!*value||!mode))return EINVAL;
	if(!strcmp(value,"off"))parsed=QCOM_SCM_DLOAD_NODUMP;
	else if(!strcmp(value,"full"))parsed=QCOM_SCM_DLOAD_FULLDUMP;
	else if(!strcmp(value,"mini"))parsed=QCOM_SCM_DLOAD_MINIDUMP;
	else if(!strcmp(value,"full,mini"))parsed=QCOM_SCM_DLOAD_BOTHDUMP;
	else if(!strcasecmp(value,"off")||!strcasecmp(value,"0")||
		!strcasecmp(value,"n")||!strcasecmp(value,"no")||
		!strcasecmp(value,"f")||!strcasecmp(value,"false"))
		parsed=QCOM_SCM_DLOAD_NODUMP;
	else if(!strcasecmp(value,"1")||!strcasecmp(value,"y")||
		!strcasecmp(value,"yes")||!strcasecmp(value,"t")||
		!strcasecmp(value,"true")||!strcasecmp(value,"on"))
		parsed=QCOM_SCM_DLOAD_FULLDUMP;
	else return EINVAL;
	*mode=parsed;
	return 0;
}

qcom_scm_dload_source qcom_scm_select_download_mode(const char*cmdline,uint32_t*mode){
	static const char key[]="qcom_scm.download_mode";
	const char*cursor=cmdline;
	uint32_t parsed;
	bool found=false;
	if(!mode)return QCOM_SCM_DLOAD_INVALID;
	*mode=QCOM_SCM_DLOAD_FULLDUMP;
	if(!cursor||!*cursor)return QCOM_SCM_DLOAD_DEFAULT;
	while(*cursor){
		const char*end;
		size_t length;
		while(*cursor&&isspace((unsigned char)*cursor))cursor++;
		if(!*cursor)break;
		end=cursor;
		while(*end&&!isspace((unsigned char)*end))end++;
		length=(size_t)(end-cursor);
		if(length>sizeof(key)-1U&&!strncmp(cursor,key,sizeof(key)-1U)&&
			cursor[sizeof(key)-1U]=='='){
			char value[CMDLINE_VALUE_MAX];
			size_t value_length;
			if(found){
				*mode=QCOM_SCM_DLOAD_NODUMP;
				return QCOM_SCM_DLOAD_INVALID;
			}
			found=true;
			value_length=length-(sizeof(key)-1U)-1U;
			if(!value_length||value_length>=sizeof(value)){
				*mode=QCOM_SCM_DLOAD_NODUMP;
				return QCOM_SCM_DLOAD_INVALID;
			}
			memcpy(value,cursor+sizeof(key),value_length);
			value[value_length]=0;
			if(qcom_scm_parse_download_mode(value,&parsed)!=0){
				*mode=QCOM_SCM_DLOAD_NODUMP;
				return QCOM_SCM_DLOAD_INVALID;
			}
			*mode=parsed;
		}else if(length==sizeof(key)-1U&&!strncmp(cursor,key,sizeof(key)-1U)){
			*mode=QCOM_SCM_DLOAD_NODUMP;
			return QCOM_SCM_DLOAD_INVALID;
		}
		cursor=end;
	}
	return found?QCOM_SCM_DLOAD_EXPLICIT:QCOM_SCM_DLOAD_DEFAULT;
}

static const char*qcom_scm_dload_source_name(qcom_scm_dload_source source){
	switch(source){
		case QCOM_SCM_DLOAD_EXPLICIT:return "explicit";
		case QCOM_SCM_DLOAD_INVALID:return "invalid";
		default:return "default";
	}
}

static const char*qcom_scm_dload_method(const qcom_scm_state*scm){
	if(scm->dload_address)return "tcsr";
	if(scm->dload_service_available)return "scm";
	return "none";
}

static void qcom_scm_dload_log(
	qcom_scm_state*scm,const char*phase,uint32_t mode,uint32_t bits,
	const char*result,int error,bool bits_valid,const char*reason
){
	const char*guard;
	const char*pre=scm->reboot_registered?"ready":"failed";
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	guard="off-only";
#else
	guard="normal";
#endif
	if(scm->dev){
		if(scm->dload_address){
			if(bits_valid)dev_dbg(scm->dev,
				"dload phase=%s source=%s requested=%u mode=%u method=%s guard=%s result=%s errno=%d address=%#"FMT_H64" bits=0x%02x pre=%s reason=%s\n",
				phase,qcom_scm_dload_source_name(scm->dload_source),scm->dload_requested,
				mode,qcom_scm_dload_method(scm),guard,result,error,scm->dload_address,
				(unsigned)(bits&QCOM_SCM_DLOAD_MASK),pre,reason);
			else dev_dbg(scm->dev,
				"dload phase=%s source=%s requested=%u mode=%u method=%s guard=%s result=%s errno=%d address=%#"FMT_H64" bits=- pre=%s reason=%s\n",
				phase,qcom_scm_dload_source_name(scm->dload_source),scm->dload_requested,
				mode,qcom_scm_dload_method(scm),guard,result,error,scm->dload_address,
				pre,reason);
		}else dev_dbg(scm->dev,
			"dload phase=%s source=%s requested=%u mode=%u method=%s guard=%s result=%s errno=%d address=- bits=- pre=%s reason=%s\n",
			phase,qcom_scm_dload_source_name(scm->dload_source),scm->dload_requested,
			mode,qcom_scm_dload_method(scm),guard,result,error,pre,reason);
	}else log_debug(
		"dload phase=%s source=%s requested=%u mode=%u method=%s guard=%s result=%s errno=%d address=%s bits=%s pre=%s reason=%s",
		phase,qcom_scm_dload_source_name(scm->dload_source),scm->dload_requested,
		mode,qcom_scm_dload_method(scm),guard,result,error,
		scm->dload_address?"set":"-",bits_valid?"set":"-",pre,reason);
}

uint32_t qcom_scm_apply_download_policy(qcom_scm_state*scm,const char*cmdline){
	uint32_t mode;
	qcom_scm_dload_source source=qcom_scm_select_download_mode(cmdline,&mode);
	scm->dload_source=source;
	scm->dload_requested=source==QCOM_SCM_DLOAD_INVALID?QCOM_SCM_DLOAD_NODUMP:mode;
	scm->dload_sdi_disable=scm->dload_requested==QCOM_SCM_DLOAD_NODUMP;
	if(scm->dev){
		fdt tree=of_node_get_fdt(&scm->dev->of);
		scm->dload_sdi_disable=scm->dload_sdi_disable||
			(tree&&fdt_getprop(tree,scm->dev->of.node,
			"qcom,sdi-enabled",NULL));
	}
	return mode;
}

void qcom_scm_probe_download_mode(
	qcom_scm_state*scm,const char*cmdline,const qcom_scm_test_transport*transport
){
	uint32_t mode,bits=UINT32_MAX,requested;
	qcom_scm_dload_source source;
	int r,rollback;
	bool bits_valid;
	if(unlikely(!scm))return;
	mode=qcom_scm_apply_download_policy(scm,cmdline);
	source=scm->dload_source;
	requested=scm->dload_requested;
	scm->dload_panic_mode=0;
#ifdef CONFIG_QCOM_SCM_DLOAD_VERIFY_OFF_ONLY
	if(source!=QCOM_SCM_DLOAD_EXPLICIT||mode!=QCOM_SCM_DLOAD_NODUMP)
		if(scm->dev)dev_error(scm->dev,"dload guard rejected request\n");
#endif
	if(mode&& !scm->reboot_registered){
		if(scm->dev)dev_error(scm->dev,"dload non-zero request rejected without PRE notifier\n");
		mode=QCOM_SCM_DLOAD_NODUMP;
	}
	if(scm->dload_dt_error)r=scm->dload_dt_error;
	else r=qcom_scm_set_download_mode_state_with_transport(scm,mode,transport,&bits);
	bits_valid=bits!=UINT32_MAX;
	if(!r){
		if(scm->dload_address){
			bits_valid=true;
			scm->dload_panic_mode=mode;
			qcom_scm_dload_log(scm,"probe",mode,bits,"verified",0,bits_valid,
				requested!=mode?"backstop":"none");
		}else if(scm->dload_service_available)
			qcom_scm_dload_log(scm,"probe",mode,0,"accepted",0,false,"none");
		else qcom_scm_dload_log(scm,"probe",mode,0,"unavailable",0,false,"none");
	}else{
		qcom_scm_dload_log(scm,"probe",mode,bits,"error",r,bits_valid,"none");
	}
	if(r&&!scm->dload_dt_error&&(mode||source==QCOM_SCM_DLOAD_EXPLICIT)){
		uint32_t rollback_bits=UINT32_MAX;
		bool rollback_bits_valid;
		rollback=qcom_scm_set_download_mode_state_with_transport(scm,
			QCOM_SCM_DLOAD_NODUMP,transport,&rollback_bits);
		rollback_bits_valid=rollback_bits!=UINT32_MAX;
		qcom_scm_dload_log(scm,"rollback",QCOM_SCM_DLOAD_NODUMP,rollback_bits,
			rollback?"error":scm->dload_address?"verified":
			scm->dload_service_available?"accepted":"unavailable",rollback,
			rollback_bits_valid,"none");
	}
	if(scm->dload_sdi_disable){
		r=qcom_scm_disable_sdi_state_with_transport(scm,transport);
		if(scm->dev)dev_dbg(scm->dev,"restart SDI disable result %d",r);
	}
}

void qcom_scm_panic_state(qcom_scm_state*scm,const qcom_scm_test_transport*transport){
	uint32_t bits=UINT32_MAX;
	const char*result;
	int r;
	if(!scm||!scm->dload_panic_mode)return;
	r=qcom_scm_set_download_mode_state_with_transport(scm,scm->dload_panic_mode,transport,&bits);
	result=r?"error":scm->dload_address?"verified":
		scm->dload_service_available?"accepted":"unavailable";
	qcom_scm_dload_log(scm,"panic",scm->dload_panic_mode,bits,result,r,
		bits!=UINT32_MAX,"panic");
}

void qcom_scm_panic(void*data,unsigned event){
	(void)event;
	qcom_scm_panic_state(data,NULL);
}

static void qcom_scm_clear_download_mode(
	qcom_scm_state*scm,const qcom_scm_test_transport*transport,const char*reason
){
	uint32_t bits=UINT32_MAX,retry_bits=UINT32_MAX;
	int r,retry;
	if(!scm)return;
	scm->dload_panic_mode=0;
	if(scm->dload_dt_error){
		qcom_scm_dload_log(scm,"pre",QCOM_SCM_DLOAD_NODUMP,bits,"error",
			scm->dload_dt_error,false,reason);
	}else{
		r=qcom_scm_set_download_mode_state_with_transport(scm,QCOM_SCM_DLOAD_NODUMP,transport,&bits);
		if(!r)qcom_scm_dload_log(scm,"pre",QCOM_SCM_DLOAD_NODUMP,bits,
			scm->dload_address?"verified":scm->dload_service_available?"accepted":"unavailable",
			0,bits!=UINT32_MAX,reason);
		else{
			qcom_scm_dload_log(scm,"pre",QCOM_SCM_DLOAD_NODUMP,bits,"error",r,
				bits!=UINT32_MAX,reason);
			retry=qcom_scm_set_download_mode_state_with_transport(scm,
				QCOM_SCM_DLOAD_NODUMP,transport,&retry_bits);
			qcom_scm_dload_log(scm,"pre-retry",QCOM_SCM_DLOAD_NODUMP,retry_bits,
				retry?"error":scm->dload_address?"verified":
				scm->dload_service_available?"accepted":"unavailable",retry,
				retry_bits!=UINT32_MAX,reason);
		}
	}
	if(scm->dload_sdi_disable||!scm->dload_requested){
		r=qcom_scm_disable_sdi_state_with_transport(scm,transport);
		if(scm->dev)dev_dbg(scm->dev,"restart SDI disable result %d",r);
	}
}

void qcom_scm_shutdown_state(qcom_scm_state*scm,const qcom_scm_test_transport*transport){
	qcom_scm_clear_download_mode(scm,transport,"shutdown");
}

/* Preserve the selected download mode on panic; clear it on orderly reboot. */
void qcom_scm_reboot(kern_reboot_notify_data*data){
	const char*reason;
	if(kern_panic_in_progress())return;
	if(data&&data->flags&REBOOT_NOTIFY_WATCHDOG_BACKSTOP)return;
	if(!data)reason="reboot";
	else if(data->mode==REBOOT_POWER_OFF||data->mode==REBOOT_HALT)reason="shutdown";
	else reason="reboot";
	qcom_scm_clear_download_mode(data?data->data:NULL,NULL,reason);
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

#include"psci-firmware.h"

uint64_t psci_func_call(psci_ctx*psci,uint64_t id,uint64_t a0,uint64_t a1,uint64_t a2){
	arm_smccc_res res;
	if(unlikely(!psci))return psci_ret_unknown;
	switch(psci->method){
		case arm_call_method_smc:arm_smccc_smc(id,a0,a1,a2,0,0,0,0,&res);break;
		case arm_call_method_hvc:arm_smccc_hvc(id,a0,a1,a2,0,0,0,0,&res);break;
		default:return psci_ret_unknown;
	}
	return res.a0;
}

/* PSCI status codes are 32-bit; firmware may leave the upper half of x0 clear. */
static psci_ret psci_status_call(psci_ctx*psci,uint64_t id,uint64_t a0,uint64_t a1,uint64_t a2){
	return (psci_ret)(int32_t)psci_func_call(psci,id,a0,a1,a2);
}

uint32_t psci_get_version(psci_ctx*psci){
	if(unlikely(!psci||!psci->version))return 0;
	uint32_t ver=psci->real_version;
	if(!ver)ver=psci->version->version;
	if(ver<PSCI_VERSION(0,2))return ver;
	return psci_func_call(psci,PSCI_0_2_FN_PSCI_VERSION,0,0,0);
}

psci_ret psci_set_osi_mode(psci_ctx*psci,bool enable){
	if(unlikely(!psci||psci->real_version==0))
		return psci_ret_invalid_params;
	if(unlikely(psci->real_version<PSCI_VERSION(1,0)))
		return psci_ret_not_supported;
	uint64_t mode=enable?PSCI_1_0_SUSPEND_MODE_OSI:PSCI_1_0_SUSPEND_MODE_PC;
	psci_ret r=psci_status_call(psci,PSCI_1_0_FN_SET_SUSPEND_MODE,mode,0,0);
	if(unlikely(r!=psci_ret_success))dev_err(
		psci->dev,"failed to set %s mode: %s",
		enable?"OSI":"PC",psci_ret_to_string(r,"unknown")
	);
	return r;
}

psci_ret psci_cpu_suspend(psci_ctx*psci,uint32_t state,void*entry){
	if(unlikely(!psci||psci->real_version==0))
		return psci_ret_invalid_params;
	if(!psci->feat_cpu_suspend)return psci_ret_not_supported;
	uint32_t tgt=psci->real_version>=PSCI_VERSION(0,2)?
		PSCI_FN_NATIVE(0_2,CPU_SUSPEND):psci->func_ids.cpu_suspend;
	if(unlikely(tgt==0))return psci_ret_not_supported;
	return psci_status_call(psci,tgt,state,(uint64_t)(uintptr_t)entry,0);
}

psci_ret psci_cpu_off(psci_ctx*psci,uint32_t state){
	if(unlikely(!psci||psci->real_version==0))
		return psci_ret_invalid_params;
	uint32_t tgt=psci->real_version>=PSCI_VERSION(0,2)?
		PSCI_0_2_FN_CPU_OFF:psci->func_ids.cpu_off;
	if(unlikely(tgt==0))return psci_ret_not_supported;
	return psci_status_call(psci,tgt,state,0,0);
}

psci_ret psci_cpu_on(psci_ctx*psci,uint64_t cpu,void*entry){
	if(unlikely(!psci||psci->real_version==0))
		return psci_ret_invalid_params;
	uint32_t tgt=psci->real_version>=PSCI_VERSION(0,2)?
		PSCI_FN_NATIVE(0_2,CPU_ON):psci->func_ids.cpu_on;
	if(unlikely(tgt==0))return psci_ret_not_supported;
	return psci_status_call(psci,tgt,cpu,(uint64_t)(uintptr_t)entry,0);
}

psci_ret psci_migrate(psci_ctx*psci,uint32_t cpu){
	if(unlikely(!psci||psci->real_version==0))
		return psci_ret_invalid_params;
	uint32_t tgt=psci->real_version>=PSCI_VERSION(0,2)?
		PSCI_FN_NATIVE(0_2,MIGRATE):psci->func_ids.migrate;
	if(unlikely(tgt==0))return psci_ret_not_supported;
	return psci_status_call(psci,tgt,cpu,0,0);
}

uint32_t psci_affinity_info(psci_ctx*psci,uint64_t target,uint32_t low_level){
	if(unlikely(!psci))RET(EINVAL);
	if(unlikely(psci->real_version<PSCI_VERSION(0,2)))RET(ENOTSUP);
	return psci_func_call(psci,PSCI_FN_NATIVE(0_2,AFFINITY_INFO),target,low_level,0);
}

uint32_t psci_migrate_info_type(psci_ctx*psci){
	if(unlikely(!psci))RET(EINVAL);
	if(unlikely(psci->real_version<PSCI_VERSION(0,2)))RET(ENOTSUP);
	return psci_func_call(psci,PSCI_0_2_FN_MIGRATE_INFO_TYPE,0,0,0);
}

uint64_t psci_migrate_info_up_cpu(psci_ctx*psci){
	if(unlikely(!psci||psci->real_version<PSCI_VERSION(0,2)))return 0;
	return psci_func_call(psci,PSCI_FN_NATIVE(0_2,MIGRATE_INFO_UP_CPU),0,0,0);
}

psci_ret psci_sys_cold_reset(psci_ctx*psci){
	if(unlikely(!psci))return psci_ret_invalid_params;
	if(unlikely(psci->real_version<PSCI_VERSION(0,2)))
		return psci_ret_not_supported;
	psci_func_call(psci,PSCI_0_2_FN_SYSTEM_RESET,0,0,0);
	dev_warn(psci->dev,"system reset unexpected return");
	return psci_ret_internal_failure;
}

psci_ret psci_sys_warm_reset(psci_ctx*psci){
	psci_ret ret;
	if(unlikely(!psci))return psci_ret_invalid_params;
	if(psci->real_version<PSCI_VERSION(1,1))goto fallback;
	if(!psci->feat_sys_reset2)goto fallback;
	ret=psci_status_call(psci,PSCI_FN_NATIVE(1_1,SYSTEM_RESET2),0,0,0);
	if(ret!=psci_ret_not_supported)return ret;
	fallback:return psci_sys_cold_reset(psci);
}

psci_ret psci_sys_power_off(psci_ctx*psci){
	if(unlikely(!psci))return psci_ret_invalid_params;
	if(unlikely(psci->real_version<PSCI_VERSION(0,2)))
		return psci_ret_not_supported;
	psci_func_call(psci,PSCI_0_2_FN_SYSTEM_OFF,0,0,0);
	dev_warn(psci->dev,"system off unexpected return");
	return psci_ret_internal_failure;
}

int psci_sys_suspend(psci_ctx*psci,void*entry,uintn_t context){
	if(unlikely(!psci))return psci_ret_invalid_params;
	if(!psci->feat_sys_suspend)return psci_ret_not_supported;
	if(unlikely(psci->real_version<PSCI_VERSION(1,0)))
		return psci_ret_not_supported;
	#if defined(__aarch64__)
	return (psci_ret)(int32_t)arm64_psci_system_suspend(
		psci,PSCI_FN_NATIVE(1_0,SYSTEM_SUSPEND),entry,context
	);
	#else
	return psci_status_call(
		psci,PSCI_FN_NATIVE(1_0,SYSTEM_SUSPEND),
		(uintn_t)entry,context,0
	);
	#endif
}

psci_ret psci_features(psci_ctx*psci,uint32_t func_id){
	if(unlikely(!psci))return psci_ret_invalid_params;
	if(unlikely(psci->real_version<PSCI_VERSION(1,0)))
		return psci_ret_not_supported;
	return psci_status_call(psci,PSCI_1_0_FN_PSCI_FEATURES,func_id,0,0);
}


#define TAG "psci"
#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<platform.h>
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/mm/memory.h>
#include<kernel/task/task.h>
#include<kernel/core/driver.h>
#include<kernel/soc/firmware/psci.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/cpu-power.h>
#if defined(__aarch64__)
#include<cpu-power.h>
#endif
#include"../firmware/psci/psci-firmware.h"

typedef struct psci_powerdown_snapshot{
	arm_call_method method;
	uint32_t off_function;
	uint32_t affinity_function;
}psci_powerdown_snapshot;

static_assert(sizeof(psci_powerdown_snapshot)<=sizeof(((cpu_powerdown*)0)->data),"PSCI shutdown snapshot capacity");

static int psci_snapshot_is_off(const cpu_powerdown*request,bool*off){
	psci_powerdown_snapshot snapshot;
	arm_smccc_res result;
	memcpy(&snapshot,request->data,sizeof(snapshot));
	if(snapshot.method==arm_call_method_hvc)
		arm_smccc_hvc(snapshot.affinity_function,request->identity,0,0,0,0,0,0,&result);
	else if(snapshot.method==arm_call_method_smc)
		arm_smccc_smc(snapshot.affinity_function,request->identity,0,0,0,0,0,0,&result);
	else return EINVAL;
	int32_t state=(int32_t)result.a0;
	if(state<0)return psci_ret_to_errno(state,EIO);
	if(state!=PSCI_0_2_AFFINITY_LEVEL_ON&&state!=PSCI_0_2_AFFINITY_LEVEL_OFF&&state!=PSCI_0_2_AFFINITY_LEVEL_ON_PENDING)return EIO;
	*off=state==PSCI_0_2_AFFINITY_LEVEL_OFF;
	return 0;
}

static int psci_snapshot_power_off(const cpu_powerdown*request){
#if defined(__aarch64__)
	psci_powerdown_snapshot snapshot;
	memcpy(&snapshot,request->data,sizeof(snapshot));
	int64_t result=arm64_cpu_power_off(snapshot.method,snapshot.off_function);
	int32_t status=(int32_t)result;
	return status?psci_ret_to_errno(status,EIO):EIO;
#else
	(void)request;
	return ENOTSUP;
#endif
}

static const cpu_powerdown_ops psci_powerdown_ops={
	.power_off=psci_snapshot_power_off,
	.is_off=psci_snapshot_is_off,
};

static int psci_cpu_prepare_powerdown(cpu*c,cpu_powerdown*request){
	device*dev=device_find_by_driver_id("arm-psci");
	if(!dev||dev->status!=DEVICE_STARTED||!dev->data)return EPROBE_DEFER;
	psci_ctx*ctx=dev->data;
	if(ctx->real_version<PSCI_VERSION(0,2))return ENOTSUP;
	if(ctx->method!=arm_call_method_smc&&ctx->method!=arm_call_method_hvc)return ENOTSUP;
#if !defined(__aarch64__)
	(void)c;
	(void)request;
	return ENOTSUP;
#else
	if(ctx->real_version>=PSCI_VERSION(1,0)){
		if(psci_features(ctx,PSCI_0_2_FN_CPU_OFF)<0||psci_features(ctx,PSCI_0_2_FN64_AFFINITY_INFO)<0)return ENOTSUP;
	}
	uint32_t resident_type=psci_migrate_info_type(ctx);
	if(resident_type==PSCI_0_2_TOS_UP_MIGRATE||resident_type==PSCI_0_2_TOS_UP_NO_MIGRATE){
		uint64_t resident=psci_migrate_info_up_cpu(ctx);
		if(resident==c->cpu_id)return EPERM;
	}
	psci_powerdown_snapshot snapshot={
		.method=ctx->method,
		.off_function=PSCI_0_2_FN_CPU_OFF,
		.affinity_function=PSCI_0_2_FN64_AFFINITY_INFO,
	};
	request->identity=c->cpu_id;
	request->ops=&psci_powerdown_ops;
	memcpy(request->data,&snapshot,sizeof(snapshot));
	bool off=false;
	int error=psci_snapshot_is_off(request,&off);
	if(error)return error;
	return off?EIO:0;
#endif
}

static int psci_cpu_ops_init(cpu*c cdecl_attr_unused){
	device*dev=device_find_by_driver_id("arm-psci");
	if(unlikely(!dev))RET(EPROBE_DEFER);
	if(dev->status==DEVICE_STARTED)RET(0);
	RET(driver_call_probe(dev));
}

static int psci_cpu_ops_on(cpu*c){
	psci_ctx*ctx;
	device*dev=device_find_by_driver_id("arm-psci");
	if(unlikely(!dev||dev->status!=DEVICE_STARTED))RET(EPROBE_DEFER);
	if(unlikely(!(ctx=dev->data)))RET(ENOTSUP);
	uintn_t entry=mm_virt_to_phys((uintn_t)secondary_cpu_entry);
	if(unlikely(entry==UINTN_MAX))RET(ENOEXEC);
	psci_ret ret=psci_cpu_on(ctx,c->cpu_id,(void*)entry);
	if(unlikely(ret!=psci_ret_success))log_warn(
		"send psci boot cpu request to %"FMT_U64" failed: %s",
		c->cpu_id,psci_ret_to_string(ret,"unknown")
	);
	RET(psci_ret_to_errno(ret,ENOSYS));
}

static int psci_cpu_ops_off(cpu*c){
	psci_ctx*ctx;
	device*dev=device_find_by_driver_id("arm-psci");
	if(unlikely(!dev||dev->status!=DEVICE_STARTED))RET(EPROBE_DEFER);
	if(unlikely(!(ctx=dev->data)))RET(ENOTSUP);
	uint32_t state=UINT32_C(1)<<PSCI_0_2_POWER_STATE_TYPE_SHIFT;
	psci_ret ret=psci_cpu_off(ctx,state);
	if(unlikely(ret!=psci_ret_success))log_warn(
		"send psci shutdown cpu request to %"FMT_U64" failed: %s",
		c->cpu_id,psci_ret_to_string(ret,"unknown")
	);
	RET(psci_ret_to_errno(ret,ENOSYS));
}

REGISTER_CPU_OPS(psci){
	.name     = "psci",
	.cpu_init = psci_cpu_ops_init,
	.cpu_on   = psci_cpu_ops_on,
	.cpu_off  = psci_cpu_ops_off,
	.prepare_powerdown = psci_cpu_prepare_powerdown,
};

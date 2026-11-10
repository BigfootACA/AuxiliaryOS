#include"psci-firmware.h"
#if defined(__aarch64__)
#include<mitigations.h>
#endif

static void psci_init_smccc(psci_ctx*psci){
	uint32_t ver=ARM_SMCCC_VERSION_1_0;
	psci_ret r=psci_features(psci,ARM_SMCCC_VERSION_FUNC_ID);
	if(r!=psci_ret_not_supported){
		u32 ret=psci_func_call(psci,ARM_SMCCC_VERSION_FUNC_ID,0,0,0);
		if(ret>=ARM_SMCCC_VERSION_1_1){
			arm_smccc_version_init(ret,psci->method);
			ver=ret;
		}
	}
	dev_info(
		psci->dev,"secure monitor calling convention v%d.%d",
		PSCI_VERSION_MAJOR(ver),PSCI_VERSION_MINOR(ver)
	);
}

static void psci_init_features(psci_ctx*psci){
	psci->feat_cpu_suspend=psci_have_feature(psci,PSCI_FN_NATIVE(0_2,CPU_SUSPEND));
	psci->feat_sys_suspend=psci_have_feature(psci,PSCI_FN_NATIVE(1_0,SYSTEM_SUSPEND));
	psci->feat_sys_reset2=psci_have_feature(psci,PSCI_FN_NATIVE(1_1,SYSTEM_RESET2));
}

static int psci_probe_1_0(psci_ctx*ctx){
	if(unlikely(!ctx))RET(EINVAL);
	if(ctx->real_version<psci_1_0.version)
		e_dev_err(EINVAL,ctx->dev,"conflict psci version");
	psci_init_smccc(ctx);
	psci_init_features(ctx);
	#if defined(__aarch64__)
	arm64_mitigations_init();
	#endif
	RET(0);
}

const psci_version psci_1_0={
	.ver_str = "v1.0+",
	.version = PSCI_VERSION(1,0),
	.init    = psci_probe_1_0,
};

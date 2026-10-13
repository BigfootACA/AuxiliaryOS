#include"psci-firmware.h"

static int psci_probe_0_1(psci_ctx*ctx){
	if(unlikely(!ctx))RET(EINVAL);
	if(ctx->real_version!=psci_0_1.version)
		e_dev_err(EINVAL,ctx->dev,"conflict psci version");
	ctx->feat_cpu_suspend=(ctx->func_ids.cpu_suspend!=0);
	RET(0);
}

const psci_version psci_0_1={
	.ver_str = "v0.1",
	.version = PSCI_VERSION(0,1),
	.init    = psci_probe_0_1,
};

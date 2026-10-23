#include"psci-firmware.h"

static int psci_probe_0_2(psci_ctx*ctx){
	if(unlikely(!ctx))RET(EINVAL);
	/* Every later PSCI keeps the v0.2 calls, so a tree naming only v0.2 may sit on newer firmware. */
	if(ctx->real_version<psci_0_2.version)
		e_dev_err(EINVAL,ctx->dev,"conflict psci version");
	ctx->feat_cpu_suspend=true;
	RET(0);
}

const psci_version psci_0_2={
	.ver_str = "v0.2",
	.version = PSCI_VERSION(0,2),
	.init    = psci_probe_0_2,
};

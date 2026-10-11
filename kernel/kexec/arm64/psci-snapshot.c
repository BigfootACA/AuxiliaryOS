/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/reset-handoff.h>
#include<kernel/core/initdata.h>
#include"../../drivers/soc/firmware/psci/psci-firmware.h"

static int capture_psci(reset_handoff_state*state){
	device*dev=device_find_by_driver_id("arm-psci");
	if(!dev)return ENODEV;
	spinlock_lock(&dev->lock);
	psci_ctx*context=dev->data;
	int error=ENOTSUP;
	if(dev->status!=DEVICE_STARTED||!context)error=ENODEV;
	else if(context->real_version>=PSCI_VERSION(0,2)){
		if(context->method==arm_call_method_hvc)state->conduit=RESET_HANDOFF_HVC;
		else if(context->method==arm_call_method_smc)state->conduit=RESET_HANDOFF_SMC;
		if(state->conduit!=RESET_HANDOFF_UNAVAILABLE){
			state->cold=PSCI_0_2_FN_SYSTEM_RESET;
			state->warm=context->feat_sys_reset2?PSCI_1_1_FN64_SYSTEM_RESET2:PSCI_0_2_FN_SYSTEM_RESET;
			state->power_off=PSCI_0_2_FN_SYSTEM_OFF;
			state->warm_argument=0;
			error=0;
		}
	}
	spinlock_unlock(&dev->lock);
	return error;
}

static reset_handoff_provider psci_provider={.name="psci",.snapshot=capture_psci};

static int register_psci_snapshot(void){
	return reset_handoff_register(&psci_provider);
}

REGISTER_TASK_INIT(register_psci_snapshot);

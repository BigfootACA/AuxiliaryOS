/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_ARCH_ARM_SHARED_SMCCC_PRIVATE_H
#define _KERNEL_ARCH_ARM_SHARED_SMCCC_PRIVATE_H

#include<stdint.h>
#include<call.h>
#include<smccc.h>

typedef void (*arm_smccc_probe_call)(u32 function, u32 argument,
				     struct arm_smccc_res *result);

static inline void arm_smccc_probe_soc_id(u32 version,
					  arm_call_method conduit,
					  arm_smccc_probe_call call,
					  int32_t *soc_version,
					  int32_t *soc_revision)
{
	struct arm_smccc_res result;

	if (version < ARM_SMCCC_VERSION_1_2)
		return;
	if (conduit == arm_call_method_unknown)
		return;
	call(ARM_SMCCC_ARCH_FEATURES_FUNC_ID, ARM_SMCCC_ARCH_SOC_ID, &result);
	if ((int32_t)result.a0 < 0)
		return;
	call(ARM_SMCCC_ARCH_SOC_ID, 0, &result);
	*soc_version = (int32_t)result.a0;
	call(ARM_SMCCC_ARCH_SOC_ID, 1, &result);
	*soc_revision = (int32_t)result.a0;
}

#endif

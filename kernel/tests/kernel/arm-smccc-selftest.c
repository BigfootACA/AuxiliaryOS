// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "smccc-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include "../../arch/arm-shared/lib/smccc-private.h"

static unsigned int test_calls;
static u32 test_function[3];
static u32 test_argument[3];

static void test_invoke(u32 function, u32 argument,
			struct arm_smccc_res *result)
{
	if (test_calls < ARRAY_SIZE(test_function)) {
		test_function[test_calls] = function;
		test_argument[test_calls] = argument;
	}
	test_calls++;
	if (function == ARM_SMCCC_ARCH_FEATURES_FUNC_ID)
		result->a0 = SMCCC_RET_SUCCESS;
	else
		result->a0 = argument ? 0x5678 : 0x1234;
}

static int smccc_soc_id_selftest(void)
{
	int32_t version = -1, revision = -1;
	int r = 0;

	test_calls = 0;
	arm_smccc_probe_soc_id(ARM_SMCCC_VERSION_1_1, arm_call_method_smc,
			       test_invoke, &version, &revision);
	if (test_calls || version != -1 || revision != -1) {
		log_error("FAIL: SMCCC 1.1 skips the SOC ID probe");
		r = EIO;
	}
	test_calls = 0;
	arm_smccc_probe_soc_id(ARM_SMCCC_VERSION_1_2, arm_call_method_unknown,
			       test_invoke, &version, &revision);
	if (test_calls || version != -1 || revision != -1) {
		log_error("FAIL: unknown conduit skips the SOC ID probe");
		r = EIO;
	}
	test_calls = 0;
	arm_smccc_probe_soc_id(ARM_SMCCC_VERSION_1_2, arm_call_method_smc,
			       test_invoke, &version, &revision);
	if (test_calls != 3 || version != 0x1234 || revision != 0x5678 ||
	    test_function[0] != ARM_SMCCC_ARCH_FEATURES_FUNC_ID ||
	    test_argument[0] != ARM_SMCCC_ARCH_SOC_ID ||
	    test_function[1] != ARM_SMCCC_ARCH_SOC_ID || test_argument[1] != 0 ||
	    test_function[2] != ARM_SMCCC_ARCH_SOC_ID || test_argument[2] != 1) {
		log_error("FAIL: known conduit probes the SOC ID and stores its values");
		r = EIO;
	}
	return r;
}

REGISTER_DRIVER_SELFTEST(arm_smccc_soc_id, "smccc",
			 "SMCCC SOC ID conduit probing", smccc_soc_id_selftest,
			 SELFTEST_DEFAULT);

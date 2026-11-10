#include<assert.h>
#include<defines.h>
#include<string.h>
#include<stdbool.h>
#include<stdint.h>
#include<call.h>
#include<smccc.h>
#include "smccc-private.h"
#if defined(__aarch64__)
#include<mitigations.h>
#endif

static uint32_t smccc_version=ARM_SMCCC_VERSION_1_0;
static arm_call_method smccc_conduit=arm_call_method_unknown;
static int32_t smccc_soc_id_version=smccc_ret_not_supported;
static int32_t smccc_soc_id_revision=smccc_ret_not_supported;

static void arm_smccc_invoke_probe(u32 function, u32 argument,
				   struct arm_smccc_res *result)
{
	(void)arm_smccc_1_1_invoke(function, argument, result);
}

void arm_smccc_version_init(uint32_t version,arm_call_method conduit){
	smccc_version=version,smccc_conduit=conduit;
	#if defined(__aarch64__)
	/* PSCI may be probed after the boot CPU first ran mitigation detection. */
	arm64_mitigations_cpu_init();
	#endif
	arm_smccc_probe_soc_id(version, conduit, arm_smccc_invoke_probe,
			       &smccc_soc_id_version, &smccc_soc_id_revision);
}
arm_call_method arm_smccc_1_1_get_conduit(void){
	return smccc_version<ARM_SMCCC_VERSION_1_1?
		arm_call_method_unknown:smccc_conduit;
}

uint32_t arm_smccc_get_version(void){
	return smccc_version;
}

int32_t arm_smccc_get_soc_id_version(void){
	return smccc_soc_id_version;
}

int32_t arm_smccc_get_soc_id_revision(void){
	return smccc_soc_id_revision;
}

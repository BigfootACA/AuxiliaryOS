#include<assert.h>
#include<defines.h>
#include<string.h>
#include<stdbool.h>
#include<stdint.h>
#include<call.h>
#include<smccc.h>

static uint32_t smccc_version=ARM_SMCCC_VERSION_1_0;
static arm_call_method smccc_conduit=arm_call_method_unknown;
static int32_t smccc_soc_id_version=smccc_ret_not_supported;
static int32_t smccc_soc_id_revision=smccc_ret_not_supported;

void arm_smccc_version_init(uint32_t version,arm_call_method conduit){
	struct arm_smccc_res res;
	smccc_version=version,smccc_conduit=conduit;
	if(smccc_version<ARM_SMCCC_VERSION_1_2)return;
	if(smccc_conduit!=arm_call_method_unknown)return;
	arm_smccc_1_1_invoke(ARM_SMCCC_ARCH_FEATURES_FUNC_ID,ARM_SMCCC_ARCH_SOC_ID,&res);
	if((int)res.a0<0)return;
	arm_smccc_1_1_invoke(ARM_SMCCC_ARCH_SOC_ID,0,&res);
	smccc_soc_id_version=(int32_t)res.a0;
	arm_smccc_1_1_invoke(ARM_SMCCC_ARCH_SOC_ID,1,&res);
	smccc_soc_id_revision=(int32_t)res.a0;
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

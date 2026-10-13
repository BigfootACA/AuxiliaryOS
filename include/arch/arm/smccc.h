/*
 * Copyright (c) 2015, Linaro Limited
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * ARM32 Secure Monitor Call Calling Convention
 */

#ifndef _ARM_SMCCC_H
#define _ARM_SMCCC_H

#include<stdint.h>

#define ARM_SMCCC_TYPE_SHIFT         31
#define ARM_SMCCC_CALL_CONV_SHIFT    30
#define ARM_SMCCC_OWNER_SHIFT        24
#define ARM_SMCCC_OWNER_MASK         0x3f
#define ARM_SMCCC_FUNC_MASK          0xffff
#define ARM_SMCCC_STD_CALL           0U
#define ARM_SMCCC_FAST_CALL          1U
#define ARM_SMCCC_SMC_32             0U
#define ARM_SMCCC_SMC_64             1U
#define ARM_SMCCC_CALL_VAL(type,conv,owner,func) \
	(((type)<<ARM_SMCCC_TYPE_SHIFT)|((conv)<<ARM_SMCCC_CALL_CONV_SHIFT)|\
	(((owner)&ARM_SMCCC_OWNER_MASK)<<ARM_SMCCC_OWNER_SHIFT)|\
	((func)&ARM_SMCCC_FUNC_MASK))
#define ARM_SMCCC_VERSION_1_0        0x10000
#define ARM_SMCCC_VERSION_1_1        0x10001
#define ARM_SMCCC_VERSION_1_2        0x10002
#define ARM_SMCCC_VERSION_FUNC_ID \
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,0,0)
#define ARM_SMCCC_ARCH_FEATURES_FUNC_ID \
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,0,1)
#define ARM_SMCCC_ARCH_SOC_ID \
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,0,2)
#define ARM_SMCCC_QUIRK_NONE         0
#define ARM_SMCCC_QUIRK_QCOM_A6      1
#define ARM_SMCCC_OWNER_ARCH         0
#define ARM_SMCCC_OWNER_CPU          1
#define ARM_SMCCC_OWNER_SIP          2
#define ARM_SMCCC_OWNER_OEM          3
#define ARM_SMCCC_OWNER_STANDARD     4
#define ARM_SMCCC_OWNER_STANDARD_HYP 5
#define ARM_SMCCC_OWNER_VENDOR_HYP   6
#define ARM_SMCCC_OWNER_TRUSTED_APP  48
#define ARM_SMCCC_OWNER_TRUSTED_OS   50
#define SMCCC_RET_SUCCESS            0
#define SMCCC_RET_NOT_SUPPORTED      -1
#define SMCCC_RET_NOT_REQUIRED       -2
#define SMCCC_RET_INVALID_PARAMETER  -3

#ifndef _ASM_FILE
typedef enum arm_smccc_ret{
	smccc_ret_success           = SMCCC_RET_SUCCESS,
	smccc_ret_not_supported     = SMCCC_RET_NOT_SUPPORTED,
	smccc_ret_not_required      = SMCCC_RET_NOT_REQUIRED,
	smccc_ret_invalid_parameter = SMCCC_RET_INVALID_PARAMETER,
}arm_smccc_ret;
typedef struct arm_smccc_res arm_smccc_res;
typedef struct arm_smccc_quirk arm_smccc_quirk;

struct arm_smccc_res{
	uint32_t a0;
	uint32_t a1;
	uint32_t a2;
	uint32_t a3;
};
struct arm_smccc_quirk{
	int id;
	union{
		uint32_t a6;
	}state;
};

extern void __arm_smccc_smc(
	uint32_t a0,uint32_t a1,uint32_t a2,uint32_t a3,
	uint32_t a4,uint32_t a5,uint32_t a6,uint32_t a7,
	arm_smccc_res*res,arm_smccc_quirk*quirk
);
extern void __arm_smccc_hvc(
	uint32_t a0,uint32_t a1,uint32_t a2,uint32_t a3,
	uint32_t a4,uint32_t a5,uint32_t a6,uint32_t a7,
	arm_smccc_res*res,arm_smccc_quirk*quirk
);
#define arm_smccc_smc(...) __arm_smccc_smc(__VA_ARGS__,(arm_smccc_quirk*)0)
#define arm_smccc_smc_quirk(...) __arm_smccc_smc(__VA_ARGS__)
#define arm_smccc_hvc(...) __arm_smccc_hvc(__VA_ARGS__,(arm_smccc_quirk*)0)

#if defined(HAVE_arm_call_method)
extern arm_call_method arm_smccc_1_1_get_conduit(void);
extern void arm_smccc_version_init(uint32_t version,arm_call_method conduit);
#define arm_smccc_1_1_invoke(_a0,_a1,_res) ({\
	arm_call_method _method=arm_smccc_1_1_get_conduit();\
	arm_smccc_res*_result=(_res);\
	switch(_method){\
		case arm_call_method_hvc:\
			arm_smccc_hvc((_a0),(_a1),0,0,0,0,0,0,_result);break;\
		case arm_call_method_smc:\
			arm_smccc_smc((_a0),(_a1),0,0,0,0,0,0,_result);break;\
		default:\
			if(_result)_result->a0=SMCCC_RET_NOT_SUPPORTED;\
			_method=arm_call_method_unknown;break;\
	}\
	_method;\
})
#endif
extern uint32_t arm_smccc_get_version(void);
extern int32_t arm_smccc_get_soc_id_version(void);
extern int32_t arm_smccc_get_soc_id_revision(void);
#endif
#endif

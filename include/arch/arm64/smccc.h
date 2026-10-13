/*
 * Copyright (c) 2015, Linaro Limited
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * from linux kernel source tree include/linux/arm-smccc.h
 *
 */

#ifndef _AARCH64_SMCCC_H
#define _AARCH64_SMCCC_H
#ifndef _ASM_FILE
typedef enum arm_smccc_conduit arm_smccc_conduit;
typedef enum arm_smccc_ret arm_smccc_ret;
typedef struct arm_smccc_res arm_smccc_res;
typedef struct arm_smccc_quirk arm_smccc_quirk;
typedef struct arm_smccc_1_2_regs arm_smccc_1_2_regs;
#endif
#define ARM_SMCCC_TYPE_SHIFT            31
#define ARM_SMCCC_SMC_32                0
#define ARM_SMCCC_SMC_64                1
#define ARM_SMCCC_CALL_CONV_SHIFT       30
#define ARM_SMCCC_OWNER_MASK            0x3F
#define ARM_SMCCC_OWNER_SHIFT           24
#define ARM_SMCCC_FUNC_MASK             0xFFFF
#ifdef _ASM_FILE
#define ARM_SMCCC_STD_CALL	0
#define ARM_SMCCC_FAST_CALL	1
#else
#define ARM_SMCCC_STD_CALL	0U
#define ARM_SMCCC_FAST_CALL	1U
#endif
#define ARM_SMCCC_IS_FAST_CALL(smc_val) ((smc_val)&(ARM_SMCCC_FAST_CALL<<ARM_SMCCC_TYPE_SHIFT))
#define ARM_SMCCC_IS_64(smc_val)        ((smc_val)&(ARM_SMCCC_SMC_64<<ARM_SMCCC_CALL_CONV_SHIFT))
#define ARM_SMCCC_FUNC_NUM(smc_val)     ((smc_val)&ARM_SMCCC_FUNC_MASK)
#define ARM_SMCCC_OWNER_NUM(smc_val)    (((smc_val)>>ARM_SMCCC_OWNER_SHIFT)&ARM_SMCCC_OWNER_MASK)
#define ARM_SMCCC_CALL_VAL(type,calling_convention,owner,func_num) \
	(((type)<<ARM_SMCCC_TYPE_SHIFT)|\
	((calling_convention)<<ARM_SMCCC_CALL_CONV_SHIFT)|\
	(((owner)&ARM_SMCCC_OWNER_MASK)<<ARM_SMCCC_OWNER_SHIFT)|\
	((func_num)&ARM_SMCCC_FUNC_MASK))
#define ARM_SMCCC_OWNER_ARCH                       0
#define ARM_SMCCC_OWNER_CPU                        1
#define ARM_SMCCC_OWNER_SIP                        2
#define ARM_SMCCC_OWNER_OEM                        3
#define ARM_SMCCC_OWNER_STANDARD                   4
#define ARM_SMCCC_OWNER_STANDARD_HYP               5
#define ARM_SMCCC_OWNER_VENDOR_HYP                 6
#define ARM_SMCCC_OWNER_TRUSTED_APP                48
#define ARM_SMCCC_OWNER_TRUSTED_APP_END            49
#define ARM_SMCCC_OWNER_TRUSTED_OS                 50
#define ARM_SMCCC_OWNER_TRUSTED_OS_END             63
#define ARM_SMCCC_FUNC_QUERY_CALL_UID              0xff01
#define ARM_SMCCC_QUIRK_NONE                       0
#define ARM_SMCCC_QUIRK_QCOM_A6                    1
#define ARM_SMCCC_VERSION_1_0                      0x10000
#define ARM_SMCCC_VERSION_1_1                      0x10001
#define ARM_SMCCC_VERSION_1_2                      0x10002
#define ARM_SMCCC_VERSION_1_3                      0x10003
#define ARM_SMCCC_1_3_SVE_HINT                     0x10000
#define ARM_SMCCC_VENDOR_HYP_UID_KVM_REG_0         0xb66fb428U
#define ARM_SMCCC_VENDOR_HYP_UID_KVM_REG_1         0xe911c52eU
#define ARM_SMCCC_VENDOR_HYP_UID_KVM_REG_2         0x564bcaa9U
#define ARM_SMCCC_VENDOR_HYP_UID_KVM_REG_3         0x743a004dU
#define ARM_SMCCC_KVM_FUNC_FEATURES                0
#define ARM_SMCCC_KVM_FUNC_PTP                     1
#define ARM_SMCCC_KVM_FUNC_FEATURES_2              127
#define ARM_SMCCC_KVM_NUM_FUNCS                    128
#define SMCCC_ARCH_WORKAROUND_RET_UNAFFECTED       1
#define KVM_PTP_VIRT_COUNTER                       0
#define KVM_PTP_PHYS_COUNTER                       1
#define ARM_SMCCC_VERSION_FUNC_ID                  ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,0,0)
#define ARM_SMCCC_ARCH_FEATURES_FUNC_ID            ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,0,1)
#define ARM_SMCCC_ARCH_SOC_ID                      ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,0,2)
#define ARM_SMCCC_ARCH_WORKAROUND_1                ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,0,0x8000)
#define ARM_SMCCC_ARCH_WORKAROUND_2                ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,0,0x7fff)
#define ARM_SMCCC_ARCH_WORKAROUND_3                ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,0,0x3fff)
#define ARM_SMCCC_VENDOR_HYP_CALL_UID_FUNC_ID \
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,ARM_SMCCC_OWNER_VENDOR_HYP,ARM_SMCCC_FUNC_QUERY_CALL_UID)
#define ARM_SMCCC_VENDOR_HYP_KVM_FEATURES_FUNC_ID \
	ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,ARM_SMCCC_OWNER_VENDOR_HYP,ARM_SMCCC_KVM_FUNC_FEATURES)
#define ARM_SMCCC_VENDOR_HYP_KVM_PTP_FUNC_ID       ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,ARM_SMCCC_OWNER_VENDOR_HYP,ARM_SMCCC_KVM_FUNC_PTP)
#define ARM_SMCCC_HV_PV_TIME_FEATURES              ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,ARM_SMCCC_OWNER_STANDARD_HYP,0x20)
#define ARM_SMCCC_HV_PV_TIME_ST                    ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,ARM_SMCCC_OWNER_STANDARD_HYP,0x21)
#define ARM_SMCCC_TRNG_VERSION                     ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,ARM_SMCCC_OWNER_STANDARD,0x50)
#define ARM_SMCCC_TRNG_FEATURES                    ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,ARM_SMCCC_OWNER_STANDARD,0x51)
#define ARM_SMCCC_TRNG_GET_UUID                    ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,ARM_SMCCC_OWNER_STANDARD,0x52)
#define ARM_SMCCC_TRNG_RND32                       ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_32,ARM_SMCCC_OWNER_STANDARD,0x53)
#define ARM_SMCCC_TRNG_RND64                       ARM_SMCCC_CALL_VAL(ARM_SMCCC_FAST_CALL,ARM_SMCCC_SMC_64,ARM_SMCCC_OWNER_STANDARD,0x53)
#define SMCCC_RET_SUCCESS                          0
#define SMCCC_RET_NOT_SUPPORTED                    -1
#define SMCCC_RET_NOT_REQUIRED                     -2
#define SMCCC_RET_INVALID_PARAMETER                -3
#ifndef _ASM_FILE
enum arm_smccc_ret{
	smccc_ret_success           = SMCCC_RET_SUCCESS,
	smccc_ret_not_supported     = SMCCC_RET_NOT_SUPPORTED,
	smccc_ret_not_required      = SMCCC_RET_NOT_REQUIRED,
	smccc_ret_invalid_parameter = SMCCC_RET_INVALID_PARAMETER,
};
#if defined(HAVE_uint32_t)&&defined(HAVE_uint64_t)&&defined(HAVE_int32_t)
#if defined(HAVE_arm_call_method)
extern arm_call_method arm_smccc_1_1_get_conduit(void);
extern void arm_smccc_version_init(uint32_t version,arm_call_method conduit);
#endif
extern uint32_t arm_smccc_get_version(void);
extern int32_t arm_smccc_get_soc_id_version(void);
extern int32_t arm_smccc_get_soc_id_revision(void);
struct arm_smccc_res{
	uint64_t a0;
	uint64_t a1;
	uint64_t a2;
	uint64_t a3;
};
struct arm_smccc_1_2_regs{
	uint64_t a0;
	uint64_t a1;
	uint64_t a2;
	uint64_t a3;
	uint64_t a4;
	uint64_t a5;
	uint64_t a6;
	uint64_t a7;
	uint64_t a8;
	uint64_t a9;
	uint64_t a10;
	uint64_t a11;
	uint64_t a12;
	uint64_t a13;
	uint64_t a14;
	uint64_t a15;
	uint64_t a16;
	uint64_t a17;
};
extern void arm_smccc_1_2_hvc(const arm_smccc_1_2_regs*args,arm_smccc_1_2_regs*res);
extern void arm_smccc_1_2_smc(const arm_smccc_1_2_regs*args,arm_smccc_1_2_regs*res);
struct arm_smccc_quirk{
	int id;
	union{
		uint64_t a6;
	}state;
};
extern uint64_t __arm_smccc_sve_check(uint64_t x0);
extern void __arm_smccc_smc(
	uint64_t a0,uint64_t a1,uint64_t a2,uint64_t a3,
	uint64_t a4,uint64_t a5,uint64_t a6,uint64_t a7,
	arm_smccc_res*res,arm_smccc_quirk*quirk
);
extern void __arm_smccc_hvc(
	uint64_t a0,uint64_t a1,uint64_t a2,uint64_t a3,
	uint64_t a4,uint64_t a5,uint64_t a6,uint64_t a7,
	arm_smccc_res*res,arm_smccc_quirk*quirk
);
#endif
#define arm_smccc_smc(...)        __arm_smccc_smc(__VA_ARGS__,NULL)
#define arm_smccc_smc_quirk(...)  __arm_smccc_smc(__VA_ARGS__)
#define arm_smccc_hvc(...)        __arm_smccc_hvc(__VA_ARGS__,NULL)
#define arm_smccc_hvc_quirk(...)  __arm_smccc_hvc(__VA_ARGS__)
#define SMCCC_SMC_INST            "smc #0"
#define SMCCC_HVC_INST            "hvc #0"
#define __constraint_read_2       "r"(arg0)
#define __constraint_read_3       __constraint_read_2,"r"(arg1)
#define __constraint_read_4       __constraint_read_3,"r"(arg2)
#define __constraint_read_5       __constraint_read_4,"r"(arg3)
#define __constraint_read_6       __constraint_read_5,"r"(arg4)
#define __constraint_read_7       __constraint_read_6,"r"(arg5)
#define __constraint_read_8       __constraint_read_7,"r"(arg6)
#define __constraint_read_9       __constraint_read_8,"r"(arg7)
#define __declare_arg_2(a0,res) \
	arm_smccc_res*___res=res;\
	register uint64_t arg0 asm("r0")=(u32)a0
#define __declare_arg_3(a0,a1,res) \
	typeof(a1) __a1=a1;\
	arm_smccc_res*___res=res;\
	register uint64_t arg0 asm("r0")=(u32)a0;\
	register typeof(a1) arg1 asm("r1")=__a1
#define __declare_arg_4(a0,a1,a2,res) \
	typeof(a1) __a1=a1;\
	typeof(a2) __a2=a2;\
	arm_smccc_res*___res=res;\
	register uint64_t arg0 asm("r0")=(u32)a0;\
	register typeof(a1) arg1 asm("r1")=__a1;\
	register typeof(a2) arg2 asm("r2")=__a2
#define __declare_arg_5(a0,a1,a2,a3,res)\
	typeof(a1) __a1=a1;\
	typeof(a2) __a2=a2;\
	typeof(a3) __a3=a3;\
	arm_smccc_res*___res=res;\
	register uint64_t arg0 asm("r0")=(u32)a0;\
	register typeof(a1) arg1 asm("r1")=__a1;\
	register typeof(a2) arg2 asm("r2")=__a2;\
	register typeof(a3) arg3 asm("r3")=__a3
#define __declare_arg_6(a0,a1,a2,a3,a4,res)\
	typeof(a4) __a4=a4;\
	__declare_arg_5(a0,a1,a2,a3,res);\
	register typeof(a4) arg4 asm("r4")=__a4
#define __declare_arg_7(a0,a1,a2,a3,a4,a5,res)\
	typeof(a5) __a5=a5;\
	__declare_arg_6(a0,a1,a2,a3,a4,res);\
	register typeof(a5) arg5 asm("r5")=__a5
#define __declare_arg_8(a0,a1,a2,a3,a4,a5,a6,res)\
	typeof(a6) __a6=a6;\
	__declare_arg_7(a0,a1,a2,a3,a4,a5,res);\
	register typeof(a6) arg6 asm("r6")=__a6
#define __declare_arg_9(a0,a1,a2,a3,a4,a5,a6,a7,res)\
	typeof(a7) __a7=a7;\
	__declare_arg_8(a0,a1,a2,a3,a4,a5,a6,res);\
	register typeof(a7) arg7 asm("r7")=__a7
#define __arm_smccc_1_1(inst,...) do{\
	register uint64_t r0 asm("r0");\
	register uint64_t r1 asm("r1");\
	register uint64_t r2 asm("r2");\
	register uint64_t r3 asm("r3");\
	CONCATENATE(__declare_arg_,COUNT_ARGS(__VA_ARGS__))(__VA_ARGS__);\
	asm volatile(\
		inst"\n"\
		:"=r"(r0),"=r"(r1),"=r"(r2),"=r"(r3)\
		:CONCATENATE(__constraint_read_,COUNT_ARGS(__VA_ARGS__))\
		:"memory"\
	);\
	if(___res)*___res=(typeof(*___res)){r0,r1,r2,r3};\
}while(0)
#define arm_smccc_1_1_smc(...) __arm_smccc_1_1(SMCCC_SMC_INST,__VA_ARGS__)
#define arm_smccc_1_1_hvc(...) __arm_smccc_1_1(SMCCC_HVC_INST,__VA_ARGS__)
#define __fail_smccc_1_1(...) do{\
	CONCATENATE(__declare_arg_,COUNT_ARGS(__VA_ARGS__))(__VA_ARGS__);\
	asm(""::CONCATENATE(__constraint_read_,COUNT_ARGS(__VA_ARGS__)):"memory");\
	if(___res)___res->a0=SMCCC_RET_NOT_SUPPORTED;\
}while(0)
#define arm_smccc_1_1_invoke(...) ({\
	arm_call_method method=arm_smccc_1_1_get_conduit();\
	switch(method){\
		case arm_call_method_hvc:arm_smccc_1_1_hvc(__VA_ARGS__);break;\
		case arm_call_method_smc:arm_smccc_1_1_smc(__VA_ARGS__);break;\
		default:__fail_smccc_1_1(__VA_ARGS__);method=arm_call_method_unknown;break;\
	}\
	method;\
})
#endif
#endif

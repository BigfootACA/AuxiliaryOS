/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM64 CPU Features
 *
 */

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>
#include<limits.h>
#include<platform.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/feature.h>
#include<reference/current_el.h>
#include<reference/id_aa64pfr0.h>
#include<reference/cpacr.h>

static int sve_enable(cpu_feature*feat cdecl_attr_unused){
	cpacr_data data=arm_read_cpacr_el1();
	data.SMEN=CPACR_4BIT_TRAP_EL0;
	data.ZEN=CPACR_4BIT_TRAP_EL0;
	arm_write_cpacr_el1(data);
	asm volatile(".arch_extension sve\n\tmsr zcr_el1, xzr\n\tisb");
	return 1;
}

REGISTER_CPU_FEATURE(sve){
	.id="sve",
	.name="ARM SVE (Scalable Vector Extension)",
	.default_status=CPU_FEAT_DISABLED,
	.enable_func=sve_enable,
};

REGISTER_CPU_FEATURE(sve_user){
	.id="sve-user",
	.name="ARM SVE user state",
	.enable_func=sve_enable,
};

REGISTER_CPU_FEATURE(fp16){
	.id="fp16",
	.name="ARM FP16",
};

REGISTER_CPU_FEATURE(advsimd){
	.id="advsimd",
	.name="ARM NEON Advance SIMD (Advance Single Instruction Multiple Data)",
	.default_status=CPU_FEAT_DISABLED,
};

REGISTER_CPU_FEATURE(unaligned){
	.id="unaligned",
	.name="Unaligned memory access",
	.default_status=CPU_FEAT_DISABLED,
};

REGISTER_CPU_FEATURE(el0_aarch32){
	.id="el0-aarch32",
	.name="AArch32 mode for EL0",
};

REGISTER_CPU_FEATURE(el1_aarch32){
	.id="el1-aarch32",
	.name="AArch32 mode for EL1",
};

REGISTER_CPU_FEATURE(el2_aarch32){
	.id="el2-aarch32",
	.name="AArch32 mode for EL2",
};

REGISTER_CPU_FEATURE(el3_aarch32){
	.id="el3-aarch32",
	.name="AArch32 mode for EL3",
};

REGISTER_CPU_FEATURE(el2){
	.id="el2",
	.name="ARM64 Exception Level 2 (EL2)",
};

REGISTER_CPU_FEATURE(el3){
	.id="el3",
	.name="ARM64 Exception Level 3 (EL3)",
};

REGISTER_CPU_FEATURE(spectre_v2){
	.id="spectre-v2",
	.name="ARM64 Spectre-v2 mitigation",
};

REGISTER_CPU_FEATURE(bhb_mitigation){
	.id="bhb-mitigation",
	.name="ARM64 Branch History Buffer mitigation",
};

REGISTER_CPU_FEATURE(ssbd){
	.id="ssbd",
	.name="ARM64 Speculative Store Bypass Disable",
};

REGISTER_CPU_FEATURE(kpti){
	.id="kpti",
	.name="ARM64 Kernel Page Table Isolation",
};

static void check_fp(id_aa64pfr0_fp fp){
	switch(fp){
		case ID_AA64PFR0_FP_WITH_FP16:
			cpu_feature_set_supported_by_id("fp16");//fallthrough
		case ID_AA64PFR0_FP_IMPLEMENTED:
			cpu_feature_set_supported_by_id("advsimd");//fallthrough
		default:;
	}
}

static int aa64pfr_checker(void*d cdecl_attr_unused){
	id_aa64pfr0_data data=arm_read_id_aa64pfr0_el1();
	if(data.SVE==ID_AA64PFR0_SVE_IMPLEMENTED){
		cpu_feature_set_supported_by_id("sve");
		cpu_feature_set_supported_by_id("sve-user");
	}
	check_fp(data.FP);
	check_fp(data.AdvSIMD);
	if(data.EL0==ID_AA64PFR0_EL01_A64_A32)
		cpu_feature_set_supported_by_id("el0-aarch32");
	if(data.EL1==ID_AA64PFR0_EL01_A64_A32)
		cpu_feature_set_supported_by_id("el1-aarch32");
	switch(data.EL2){
		case ID_AA64PFR0_EL23_UNIMPLEMENTED:
			WARN_IF(cpu_real_el.EL>=CURR_EL2,"EL2 not implemented but boot in EL2");
		break;
		case ID_AA64PFR0_EL23_A64_A32:
			cpu_feature_set_supported_by_id("el2-aarch32");
		//fallthrough
		case ID_AA64PFR0_EL23_ONLY_A64:
			cpu_feature_set_supported_by_id("el2");
		break;
		default:;
	}
	switch(data.EL3){
		case ID_AA64PFR0_EL23_UNIMPLEMENTED:
			WARN_IF(cpu_real_el.EL>=CURR_EL3,"EL3 not implemented but boot in EL3");
		break;
		case ID_AA64PFR0_EL23_A64_A32:
			cpu_feature_set_supported_by_id("el3-aarch32");
		//fallthrough
		case ID_AA64PFR0_EL23_ONLY_A64:
			cpu_feature_set_supported_by_id("el3");
		break;
		default:;
	}
	return 0;
}
REGISTER_CPU_FEATURE_CHECKER(aa64pfr_checker);

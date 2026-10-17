/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<reference/esr.h>
#include"execution-private.h"
#include<platform.h>
#include<reference/current_el.h>
#include<reference/sctlr.h>
#include<reference/tcr.h>
#include<reference/id_aa64mmfr0.h>
#include"arm64/cpu-state.h"
#include"arm64/thread-state.h"
#include"arm64/el2-registers.h"
#include<arch/arm64/emulated-atomic.h>
#include<arch/arm64/smccc.h>

#define EFI_ARM64_MRS_MASK UINT32_C(0xFFF00000)
#define EFI_ARM64_MRS_OPCODE UINT32_C(0xD5300000)
#define EFI_ARM64_MSR_OPCODE UINT32_C(0xD5100000)
#define EFI_ARM64_SYSTEM_OPCODE UINT32_C(0xD5000000)
#define EFI_ARM64_CACHE_MASK UINT32_C(0xFFFFFFE0)
#define EFI_ARM64_FIRMWARE_MASK UINT32_C(0xFFE0001F)
/* MSR (immediate) to PSTATE fields: op1 bits 18:16 and op2 bits 7:5 select. */
#define EFI_ARM64_PSTATE_MASK UINT32_C(0xFFF8F01F)
#define EFI_ARM64_PSTATE_OPCODE UINT32_C(0xD500401F)
#define EFI_ARM64_PSTATE_FIELD UINT32_C(0x000700E0)
#define EFI_ARM64_PSTATE_DAIFSET UINT32_C(0x000300C0)
#define EFI_ARM64_ISAR0_NATIVE_MASK UINT64_C(0x000ffffff0fffff0)
#define EFI_ARM64_ISAR1_JSCVT_MASK (UINT64_C(15)<<12)
#define EFI_ARM64_ISAR1_FCMA_MASK (UINT64_C(15)<<16)
#define EFI_ARM64_ISAR1_FRINTTS_MASK (UINT64_C(15)<<32)
#define EFI_ARM64_ISAR1_SB_MASK (UINT64_C(15)<<36)
#define EFI_ARM64_ISAR1_BF16_MASK (UINT64_C(15)<<44)
#define EFI_ARM64_ISAR1_DGH_MASK (UINT64_C(15)<<48)
#define EFI_ARM64_ISAR1_I8MM_MASK (UINT64_C(15)<<52)

typedef enum efi_arm64_system_register{
	EFI_ARM64_CURRENT_EL=EFI_ARM64_SYSREG(3,0,4,2,2),
	EFI_ARM64_SCTLR=EFI_ARM64_SYSREG(3,0,1,0,0),
	EFI_ARM64_TTBR0=EFI_ARM64_SYSREG(3,0,2,0,0),
	EFI_ARM64_TTBR1=EFI_ARM64_SYSREG(3,0,2,0,1),
	EFI_ARM64_TCR=EFI_ARM64_SYSREG(3,0,2,0,2),
	EFI_ARM64_MAIR=EFI_ARM64_SYSREG(3,0,10,2,0),
	EFI_ARM64_PAR=EFI_ARM64_SYSREG(3,0,7,4,0),
	EFI_ARM64_VBAR=EFI_ARM64_SYSREG(3,0,12,0,0),
	EFI_ARM64_TPIDR=EFI_ARM64_SYSREG(3,0,13,0,4),
	EFI_ARM64_SPSR=EFI_ARM64_SYSREG(3,0,4,0,0),
	EFI_ARM64_ELR=EFI_ARM64_SYSREG(3,0,4,0,1),
	EFI_ARM64_ESR=EFI_ARM64_SYSREG(3,0,5,2,0),
	EFI_ARM64_FAR=EFI_ARM64_SYSREG(3,0,6,0,0),
	EFI_ARM64_DAIF=EFI_ARM64_SYSREG(3,3,4,2,1),
	EFI_ARM64_SP_EL0=EFI_ARM64_SYSREG(3,0,4,1,0),
	EFI_ARM64_SPSEL=EFI_ARM64_SYSREG(3,0,4,2,0),
	EFI_ARM64_CPACR=EFI_ARM64_SYSREG(3,0,1,0,2),
	EFI_ARM64_MIDR=EFI_ARM64_SYSREG(3,0,0,0,0),
	EFI_ARM64_MPIDR=EFI_ARM64_SYSREG(3,0,0,0,5),
	EFI_ARM64_ID_PFR0=EFI_ARM64_SYSREG(3,0,0,4,0),
	EFI_ARM64_ID_DFR0=EFI_ARM64_SYSREG(3,0,0,5,0),
	EFI_ARM64_ID_MMFR0=EFI_ARM64_SYSREG(3,0,0,7,0),
	EFI_ARM64_ID_MMFR1=EFI_ARM64_SYSREG(3,0,0,7,1),
	EFI_ARM64_ID_MMFR2=EFI_ARM64_SYSREG(3,0,0,7,2),
	EFI_ARM64_ID_ISAR0=EFI_ARM64_SYSREG(3,0,0,6,0),
	EFI_ARM64_ID_ISAR1=EFI_ARM64_SYSREG(3,0,0,6,1),
	EFI_ARM64_CNTFRQ=EFI_ARM64_SYSREG(3,3,14,0,0),
	EFI_ARM64_CNTPCT=EFI_ARM64_SYSREG(3,3,14,0,1),
	EFI_ARM64_CNTVCT=EFI_ARM64_SYSREG(3,3,14,0,2),
	EFI_ARM64_CTR=EFI_ARM64_SYSREG(3,3,0,0,1),
	EFI_ARM64_PMCR=EFI_ARM64_SYSREG(3,3,9,12,0),
	EFI_ARM64_PMCCNTR=EFI_ARM64_SYSREG(3,3,9,13,0),
	EFI_ARM64_PMCNTENSET=EFI_ARM64_SYSREG(3,3,9,12,1),
	EFI_ARM64_PMCNTENCLR=EFI_ARM64_SYSREG(3,3,9,12,2),
	EFI_ARM64_PMCCFILTR=EFI_ARM64_SYSREG(3,3,14,15,7),
	EFI_ARM64_PMOVSCLR=EFI_ARM64_SYSREG(3,3,9,12,3),
	EFI_ARM64_PMOVSSET=EFI_ARM64_SYSREG(3,3,9,14,3),
	EFI_ARM64_PMINTENSET=EFI_ARM64_SYSREG(3,0,9,14,1),
	EFI_ARM64_PMINTENCLR=EFI_ARM64_SYSREG(3,0,9,14,2),
	EFI_ARM64_PMUSERENR=EFI_ARM64_SYSREG(3,3,9,14,0),
	EFI_ARM64_PMCEID0=EFI_ARM64_SYSREG(3,3,9,12,6),
	EFI_ARM64_PMCEID1=EFI_ARM64_SYSREG(3,3,9,12,7),
	EFI_ARM64_PMSELR=EFI_ARM64_SYSREG(3,3,9,12,5),
	EFI_ARM64_PMXEVTYPER=EFI_ARM64_SYSREG(3,3,9,13,1),
}efi_arm64_system_register;

typedef enum efi_arm64_processor_feature{
	EFI_ARM64_PFR0_EL0_AARCH64=1U<<0,
	EFI_ARM64_PFR0_EL1_AARCH64=1U<<4,
	EFI_ARM64_PFR0_EL2_AARCH64=1U<<8,
	EFI_ARM64_PFR0_FP_MASK=15U<<16,
	EFI_ARM64_PFR0_ADVSIMD_MASK=15U<<20,
}efi_arm64_processor_feature;

typedef enum efi_arm64_id_access_feature{
	EFI_ARM64_ID_ACCESS_UNDEFINED=0,
	EFI_ARM64_ID_ACCESS_SYSTEM_TRAP=1,
	EFI_ARM64_MMFR2_IDS_SHIFT=36,
}efi_arm64_id_access_feature;

typedef enum efi_arm64_cache_instruction{
	EFI_ARM64_DC_CVAU=0xD50B7B20,
	EFI_ARM64_DC_CVAC=0xD50B7A20,
	EFI_ARM64_DC_CIVAC=0xD50B7E20,
	EFI_ARM64_IC_IVAU=0xD50B7520,
	EFI_ARM64_IC_IALLU=0xD5087500,
	EFI_ARM64_IC_IALLUIS=0xD5087100,
}efi_arm64_cache_instruction;

typedef enum efi_arm64_firmware_instruction{
	EFI_ARM64_SMC=0xD4000003,
	EFI_ARM64_HVC=0xD4000002,
	EFI_ARM64_ERET=0xD69F03E0,
}efi_arm64_firmware_instruction;

typedef enum efi_arm64_translation_instruction{
	EFI_ARM64_AT_S1E1R=0xD5087800,
	EFI_ARM64_AT_S1E1W=0xD5087820,
	EFI_ARM64_AT_S1E0R=0xD5087840,
	EFI_ARM64_AT_S1E0W=0xD5087860,
	EFI_ARM64_AT_S1E2R=0xD50C7800,
	EFI_ARM64_AT_S1E2W=0xD50C7820,
	EFI_ARM64_TLBI_VMALLE1=0xD5088700,
	EFI_ARM64_TLBI_VAE1=0xD5088720,
	EFI_ARM64_TLBI_ASIDE1=0xD5088740,
	EFI_ARM64_TLBI_VAAE1=0xD5088760,
	EFI_ARM64_TLBI_VALE1=0xD50887A0,
	EFI_ARM64_TLBI_VAALE1=0xD50887E0,
	EFI_ARM64_TLBI_VMALLE1IS=0xD5088300,
	EFI_ARM64_TLBI_VAE1IS=0xD5088320,
	EFI_ARM64_TLBI_ASIDE1IS=0xD5088340,
	EFI_ARM64_TLBI_VAAE1IS=0xD5088360,
	EFI_ARM64_TLBI_VALE1IS=0xD50883A0,
	EFI_ARM64_TLBI_VAALE1IS=0xD50883E0,
	EFI_ARM64_TLBI_ALLE2=0xD50C8700,
	EFI_ARM64_TLBI_VAE2=0xD50C8720,
	EFI_ARM64_TLBI_VALE2=0xD50C87A0,
	EFI_ARM64_TLBI_ALLE2IS=0xD50C8300,
	EFI_ARM64_TLBI_VAE2IS=0xD50C8320,
	EFI_ARM64_TLBI_VALE2IS=0xD50C83A0,
	EFI_ARM64_TLBI_ALLE1=0xD50C8780,
	EFI_ARM64_TLBI_ALLE1IS=0xD50C8380,
	EFI_ARM64_TLBI_VMALLS12E1=0xD50C87C0,
	EFI_ARM64_TLBI_VMALLS12E1IS=0xD50C83C0,
}efi_arm64_translation_instruction;

#if defined(HAVE_cpu_context_aarch64)
static bool translation_register(efi_arm64_system_register reg,arm64_stage1_register*target){
	switch(reg){
		case EFI_ARM64_SCTLR:*target=ARM64_STAGE1_SCTLR;return true;
		case EFI_ARM64_TTBR0:*target=ARM64_STAGE1_TTBR0;return true;
		case EFI_ARM64_TTBR1:*target=ARM64_STAGE1_TTBR1;return true;
		case EFI_ARM64_TCR:*target=ARM64_STAGE1_TCR;return true;
		case EFI_ARM64_MAIR:*target=ARM64_STAGE1_MAIR;return true;
		default:return false;
	}
}

static bool thread_register(efi_arm64_system_register reg,arm64_emulated_register*target){
	switch(reg){
		case EFI_ARM64_VBAR:*target=ARM64_EMULATED_VBAR;return true;
		case EFI_ARM64_TPIDR:*target=ARM64_EMULATED_TPIDR;return true;
		case EFI_ARM64_SPSR:*target=ARM64_EMULATED_SPSR;return true;
		case EFI_ARM64_ELR:*target=ARM64_EMULATED_ELR;return true;
		case EFI_ARM64_ESR:*target=ARM64_EMULATED_ESR;return true;
		case EFI_ARM64_FAR:*target=ARM64_EMULATED_FAR;return true;
		case EFI_ARM64_DAIF:*target=ARM64_EMULATED_DAIF;return true;
		case EFI_ARM64_SP_EL0:*target=ARM64_EMULATED_SP_EL0;return true;
		case EFI_ARM64_SPSEL:*target=ARM64_EMULATED_SPSEL;return true;
		case EFI_ARM64_PAR:*target=ARM64_EMULATED_PAR;return true;
		case EFI_ARM64_CPACR:*target=ARM64_EMULATED_CPACR;return true;
		default:return false;
	}
}

static bool pmu_register(efi_arm64_system_register reg,arm64_emulated_pmu_register*target){
	switch(reg){
		case EFI_ARM64_PMCR:*target=ARM64_EMULATED_PMCR;return true;
		case EFI_ARM64_PMCCNTR:*target=ARM64_EMULATED_PMCCNTR;return true;
		case EFI_ARM64_PMCNTENSET:*target=ARM64_EMULATED_PMCNTENSET;return true;
		case EFI_ARM64_PMCNTENCLR:*target=ARM64_EMULATED_PMCNTENCLR;return true;
		case EFI_ARM64_PMCCFILTR:*target=ARM64_EMULATED_PMCCFILTR;return true;
		case EFI_ARM64_PMOVSCLR:*target=ARM64_EMULATED_PMOVSCLR;return true;
		case EFI_ARM64_PMOVSSET:*target=ARM64_EMULATED_PMOVSSET;return true;
		case EFI_ARM64_PMINTENSET:*target=ARM64_EMULATED_PMINTENSET;return true;
		case EFI_ARM64_PMINTENCLR:*target=ARM64_EMULATED_PMINTENCLR;return true;
		case EFI_ARM64_PMUSERENR:*target=ARM64_EMULATED_PMUSERENR;return true;
		case EFI_ARM64_PMCEID0:*target=ARM64_EMULATED_PMCEID0;return true;
		case EFI_ARM64_PMCEID1:*target=ARM64_EMULATED_PMCEID1;return true;
		case EFI_ARM64_PMSELR:*target=ARM64_EMULATED_PMSELR;return true;
		case EFI_ARM64_PMXEVTYPER:*target=ARM64_EMULATED_PMXEVTYPER;return true;
		default:return false;
	}
}

static bool translation_instruction(efi_execution*image,cpu_context_aarch64*cpu,uint32_t instruction){
	efi_arm64_translation_instruction operation=instruction&EFI_ARM64_CACHE_MASK;
	arm64_stage1_level level;
	arm64_stage1_level bank=ARM64_STAGE1_EL1;
	arm64_stage1_access access;
	switch(operation){
		case EFI_ARM64_AT_S1E1R:level=ARM64_STAGE1_EL1,access=ARM64_STAGE1_READ;break;
		case EFI_ARM64_AT_S1E1W:level=ARM64_STAGE1_EL1,access=ARM64_STAGE1_WRITE;break;
		case EFI_ARM64_AT_S1E0R:level=ARM64_STAGE1_EL0,access=ARM64_STAGE1_READ;break;
		case EFI_ARM64_AT_S1E0W:level=ARM64_STAGE1_EL0,access=ARM64_STAGE1_WRITE;break;
		case EFI_ARM64_AT_S1E2R:bank=level=ARM64_STAGE1_EL2,access=ARM64_STAGE1_READ;break;
		case EFI_ARM64_AT_S1E2W:bank=level=ARM64_STAGE1_EL2,access=ARM64_STAGE1_WRITE;break;
		case EFI_ARM64_TLBI_VMALLE1:case EFI_ARM64_TLBI_VAE1:case EFI_ARM64_TLBI_ASIDE1:
		case EFI_ARM64_TLBI_VAAE1:case EFI_ARM64_TLBI_VALE1:case EFI_ARM64_TLBI_VAALE1:
		case EFI_ARM64_TLBI_VMALLE1IS:case EFI_ARM64_TLBI_VAE1IS:case EFI_ARM64_TLBI_ASIDE1IS:
		case EFI_ARM64_TLBI_VAAE1IS:case EFI_ARM64_TLBI_VALE1IS:case EFI_ARM64_TLBI_VAALE1IS:
			return efi_arm64_cpu_invalidate(image->domain)==0;
		case EFI_ARM64_TLBI_ALLE2:case EFI_ARM64_TLBI_VAE2:case EFI_ARM64_TLBI_VALE2:
		case EFI_ARM64_TLBI_ALLE2IS:case EFI_ARM64_TLBI_VAE2IS:case EFI_ARM64_TLBI_VALE2IS:
			if(image->arm64_cpu.level!=ARM64_EMULATED_LEVEL_EL2)return false;
			return efi_arm64_cpu_invalidate_level(image->domain,ARM64_STAGE1_EL2)==0;
		case EFI_ARM64_TLBI_ALLE1:case EFI_ARM64_TLBI_ALLE1IS:
		case EFI_ARM64_TLBI_VMALLS12E1:case EFI_ARM64_TLBI_VMALLS12E1IS:
			if(image->arm64_cpu.level!=ARM64_EMULATED_LEVEL_EL2)return false;
			return efi_arm64_cpu_invalidate(image->domain)==0;
		default:return false;
	}
	if(bank==ARM64_STAGE1_EL2&&image->arm64_cpu.level!=ARM64_EMULATED_LEVEL_EL2)return false;
	unsigned source=instruction&31U;
	uint64_t address=source<ARRAY_SIZE(cpu->gregs)?cpu->gregs[source]:0;
	bool disabled=bank==ARM64_STAGE1_EL1&&(image->arm64_cpu.hcr&ARM64_EMULATED_HCR_TGE);
	return efi_arm64_cpu_translate_level(image->domain,bank,address,access,level,disabled,&image->arm64_cpu.registers[ARM64_EMULATED_PAR])==0;
}

static bool cache_instruction(efi_execution*image,cpu_context_aarch64*cpu,uint32_t instruction){
	efi_arm64_cache_instruction operation=instruction&EFI_ARM64_CACHE_MASK;
	/* Arm DDI0487M.c C5.3.39/40 permits treating a non-XZR Rt as XZR.
	 * Windows emits SYS encodings with X8; the operand value is ignored. */
	if(operation==EFI_ARM64_IC_IALLU||operation==EFI_ARM64_IC_IALLUIS){
		arm_data_sync_barrier();
		if(operation==EFI_ARM64_IC_IALLUIS)__asm__ volatile("ic ialluis":::"memory");
		else __asm__ volatile("ic iallu":::"memory");
		arm_data_sync_barrier();
		arm_ins_sync_barrier();
		return true;
	}
	if(operation!=EFI_ARM64_DC_CVAU&&operation!=EFI_ARM64_DC_CVAC&&operation!=EFI_ARM64_DC_CIVAC&&operation!=EFI_ARM64_IC_IVAU)return false;
	unsigned target=instruction&31U;
	uintn_t address=target<ARRAY_SIZE(cpu->gregs)?cpu->gregs[target]:0;
	uint32_t permissions=VM_READ;
	/* These are logical EL1 operations. Host CMOW controls real EL0 cache
	 * access and must not impose its rules on a privileged guest alias. */
	/* Pin authorized Normal RAM before dropping the VMA lock. Device mappings
	 * and other Runtimes' physical addresses cannot become cache operands. */
	mm_pinned_region*pin=NULL;
	uintn_t physical=0;
	if(efi_arm64_cpu_cache_pin_level(image->domain,efi_arm64_cpu_current_level(image),address,permissions,&pin,&physical))return false;
	uintn_t mapped=mm_phys_to_virt(physical);
	switch(operation){
		case EFI_ARM64_DC_CVAU:arm_clean_data_cache_to_pou_by_mva(mapped);break;
		case EFI_ARM64_DC_CVAC:arm_clean_data_cache_by_mva(mapped);break;
		case EFI_ARM64_DC_CIVAC:arm_clean_inv_data_cache_by_mva(mapped);break;
		case EFI_ARM64_IC_IVAU:arm_inv_ins_cache_to_pou_by_mva(mapped);break;
		default:break;
	}
	arm_data_sync_barrier();
	arm_ins_sync_barrier();
	mm_pinned_unref(pin);
	return true;
}
#endif

efi_patch_kind efi_execution_patch_kind(uint32_t instruction){
#if defined(HAVE_cpu_context_aarch64)
	uint32_t opcode=instruction&EFI_ARM64_MRS_MASK;
	efi_arm64_system_register reg=(efi_arm64_system_register)((instruction>>5)&UINT16_MAX);
	arm64_stage1_register translation;
	if(instruction==EFI_ARM64_SMC)return EFI_PATCH_DIRECT;
	/* Under an emulated EL2 an HVC is a hypercall that may change level. */
	if((instruction&EFI_ARM64_FIRMWARE_MASK)==EFI_ARM64_HVC)return EFI_PATCH_EXIT;
	if(opcode==EFI_ARM64_MRS_OPCODE)return reg==EFI_ARM64_CURRENT_EL?EFI_PATCH_CONSTANT:EFI_PATCH_DIRECT;
	if(opcode==EFI_ARM64_MSR_OPCODE){
		/* A new translation regime takes effect through the host view. */
		if(translation_register(reg,&translation))return EFI_PATCH_RESUME;
		/* Masks, stack selection and exception state steer the return path. */
		switch(reg){
			case EFI_ARM64_DAIF:case EFI_ARM64_SPSEL:case EFI_ARM64_SP_EL0:
			case EFI_ARM64_ELR:case EFI_ARM64_SPSR:return EFI_PATCH_EXIT;
			default:return EFI_PATCH_DIRECT;
		}
	}
	switch(instruction&EFI_ARM64_CACHE_MASK){
		case EFI_ARM64_AT_S1E1R:case EFI_ARM64_AT_S1E1W:case EFI_ARM64_AT_S1E0R:case EFI_ARM64_AT_S1E0W:
		case EFI_ARM64_DC_CVAU:case EFI_ARM64_DC_CVAC:case EFI_ARM64_DC_CIVAC:
		case EFI_ARM64_IC_IVAU:case EFI_ARM64_IC_IALLU:case EFI_ARM64_IC_IALLUIS:
			return EFI_PATCH_DIRECT;
		case EFI_ARM64_TLBI_VMALLE1:case EFI_ARM64_TLBI_VAE1:case EFI_ARM64_TLBI_ASIDE1:
		case EFI_ARM64_TLBI_VAAE1:case EFI_ARM64_TLBI_VALE1:case EFI_ARM64_TLBI_VAALE1:
		case EFI_ARM64_TLBI_VMALLE1IS:case EFI_ARM64_TLBI_VAE1IS:case EFI_ARM64_TLBI_ASIDE1IS:
		case EFI_ARM64_TLBI_VAAE1IS:case EFI_ARM64_TLBI_VALE1IS:case EFI_ARM64_TLBI_VAALE1IS:
			return EFI_PATCH_RESUME;
		default:break;
	}
	/* MSR DAIFSet only masks; unmasking may deliver pending events. */
	if((instruction&EFI_ARM64_PSTATE_MASK)==EFI_ARM64_PSTATE_OPCODE)
		return (instruction&EFI_ARM64_PSTATE_FIELD)==EFI_ARM64_PSTATE_DAIFSET?EFI_PATCH_DIRECT:EFI_PATCH_EXIT;
	/* Anything else, atomics in particular, is emulated from its own syndrome. */
	return EFI_PATCH_NONE;
#else
	(void)instruction;
	return EFI_PATCH_NONE;
#endif
}

/*
 * The trapped instruction: from the authenticated ISS of a native exit, else
 * fetched at ELR. Exception returns finish here; everything else goes by its
 * instruction word, which fetched receives.
 */
static bool emulate_register(efi_execution*image,cpu_context*context,bool native,uint32_t*fetched){
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&context->arm64;
	uint32_t instruction;
	if(context->arch!=ARCH_ARM64)return false;
	if(cpu->esr_data.EC!=ESR_EC_TRAP_SYS_REG_INS&&cpu->esr_data.EC!=ESR_EC_UNKNOWN&&cpu->esr_data.EC!=ESR_EC_TRAP_ERET)return false;
	if(native&&cpu->esr_data.EC==ESR_EC_TRAP_SYS_REG_INS){
		/* The native exit authenticates the executed instruction. Its ISS
		 * remains authoritative when writable code changes after the trap;
		 * rewalking customer tables here is both redundant and racy. */
		uint64_t syndrome=cpu->esr;
		if(syndrome>>32||!(syndrome&(UINT32_C(1)<<25))||(syndrome&(UINT32_C(7)<<22)))return false;
		instruction=EFI_ARM64_SYSTEM_OPCODE|((syndrome&1U)<<21)|(((syndrome>>20)&3U)<<19)|
			(((syndrome>>14)&7U)<<16)|(((syndrome>>10)&15U)<<12)|(((syndrome>>1)&15U)<<8)|
			(((syndrome>>17)&7U)<<5)|((syndrome>>5)&31U);
	}else if(efi_arm64_cpu_fetch_instruction(image,cpu->elr,&instruction))return false;
	if(fetched)*fetched=instruction;
	if(cpu->esr_data.EC==ESR_EC_TRAP_ERET)return instruction==EFI_ARM64_ERET&&efi_arm64_exception_return(image,cpu);
	return efi_execution_emulate_word(image,context,instruction,cpu->esr_data.EC==ESR_EC_UNKNOWN);
#else
	(void)image;
	(void)context;
	(void)native;
	(void)fetched;
	return false;
#endif
}

bool efi_execution_emulate_trapped(efi_execution*image,cpu_context*context,uint32_t*fetched){
	return emulate_register(image,context,false,fetched);
}

bool efi_execution_emulate_word(efi_execution*image,cpu_context*context,uint32_t instruction,bool undefined){
#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&context->arm64;
	uint64_t value;
	if(context->arch!=ARCH_ARM64)return false;
	if(undefined&&(instruction&EFI_ARM64_FIRMWARE_MASK)==EFI_ARM64_HVC&&
		image->arm64_cpu.highest_level==ARM64_EMULATED_LEVEL_EL2)
		return efi_arm64_hypercall(image,cpu,(uint16_t)(instruction>>5));
	if(undefined&&(instruction==EFI_ARM64_SMC||instruction==EFI_ARM64_HVC)){
		/* EL0 has no secure-monitor/hypervisor conduit. Complete SMCCC #0
		 * calls with its standard unsupported result instead of injecting an
		 * Undefined exception into firmware. Never forward guest arguments or
		 * physical addresses to the host's privileged firmware interface. */
		cpu->x0=(uint64_t)(int64_t)smccc_ret_not_supported;
		cpu->elr+=sizeof(instruction);
		return true;
	}
	if(undefined&&arm64_atomic_instruction_candidate(instruction)&&efi_arm64_cpu_atomic_fault(image,cpu))return true;
	uint32_t opcode=instruction&EFI_ARM64_MRS_MASK;
	if(opcode!=EFI_ARM64_MRS_OPCODE&&opcode!=EFI_ARM64_MSR_OPCODE){
		if(efi_arm64_pstate_instruction(image,cpu,instruction))return true;
		if(!translation_instruction(image,cpu,instruction)&&!cache_instruction(image,cpu,instruction))return false;
		cpu->elr+=sizeof(instruction);
		return true;
	}
	efi_arm64_system_register reg=(efi_arm64_system_register)((instruction>>5)&UINT16_MAX);
	unsigned target=instruction&31U;
	arm64_stage1_register translation;
	arm64_emulated_register thread;
	arm64_emulated_pmu_register pmu;
	if(opcode==EFI_ARM64_MSR_OPCODE){
		value=target<ARRAY_SIZE(cpu->gregs)?cpu->gregs[target]:0;
		int error=efi_arm64_el2_register_access(image,cpu,(efi_arm64_el2_register)reg,true,&value);
		if(error!=ENOSYS){
			if(error)return false;
			cpu->elr+=sizeof(instruction);
			return true;
		}
		if(pmu_register(reg,&pmu)){
			if(arm64_emulated_pmu_write(&image->arm64_pmu,pmu,arm_read_cntvct(),value))return false;
		}else if(thread_register(reg,&thread)){
			if(!efi_arm64_thread_write(image,cpu,thread,value))return false;
		}
		else{
			cpu_context_aarch64*active=efi_arm64_cpu_current_level(image)==ARM64_STAGE1_EL1?cpu:NULL;
			if(!translation_register(reg,&translation)||efi_arm64_cpu_write_frame(image->domain,active,translation,value))return false;
		}
		cpu->elr+=sizeof(instruction);
		return true;
	}
	int el2_error=efi_arm64_el2_register_access(image,cpu,(efi_arm64_el2_register)reg,false,&value);
	if(el2_error!=ENOSYS){
		if(el2_error)return false;
		goto read;
	}
	if(pmu_register(reg,&pmu)){
		if(arm64_emulated_pmu_read(&image->arm64_pmu,pmu,arm_read_cntvct(),&value))return false;
		goto read;
	}
	if(translation_register(reg,&translation)){
		if(efi_arm64_cpu_read(image->domain,translation,&value))return false;
		goto read;
	}
	if(thread_register(reg,&thread)){
		if(arm64_emulated_register_read(&image->arm64_cpu,cpu,thread,&value))return false;
		goto read;
	}
	switch(reg){
		/* Firmware-visible state belongs to the Runtime; trapped MRS never
		 * exposes the host privilege level or its private register state. */
		case EFI_ARM64_CURRENT_EL:
			value=image->arm64_cpu.level==ARM64_EMULATED_LEVEL_EL2?CURR_EL2:CURR_EL1;
			value<<=CURRENT_EL_BIT_OFF;
			break;
		case EFI_ARM64_MIDR:value=arm_read_midr();break;
		case EFI_ARM64_MPIDR:value=efi_arm64_boot_mpidr();break;
		case EFI_ARM64_CNTFRQ:value=arm_read_cntfrq();break;
		case EFI_ARM64_CNTPCT:value=arm_read_cntpct();break;
		case EFI_ARM64_CNTVCT:value=arm_read_cntvct();break;
		case EFI_ARM64_CTR:value=arm_read_cache_info();break;
		case EFI_ARM64_ID_DFR0:
			/* Read-only processor identification does not access or alter host
			 * debug controls. Preserve it across logical EL2/EL1 transitions. */
			__asm__ volatile("mrs %0,id_aa64dfr0_el1":"=r"(value));
			break;
		case EFI_ARM64_ID_PFR0:
			/* Scalar FP/NEON use saved native state. Only initialized AArch64
			 * exception levels are exposed; optional vector/GIC state is hidden. */
			__asm__ volatile("mrs %0,id_aa64pfr0_el1":"=r"(value));
			value&=EFI_ARM64_PFR0_FP_MASK|EFI_ARM64_PFR0_ADVSIMD_MASK;
			value|=EFI_ARM64_PFR0_EL0_AARCH64|EFI_ARM64_PFR0_EL1_AARCH64;
			if(image->arm64_cpu.highest_level==ARM64_EMULATED_LEVEL_EL2)value|=EFI_ARM64_PFR0_EL2_AARCH64;
			break;
		case EFI_ARM64_ID_MMFR0:
			value=bit_to_tcr_ps(MIN(arm_get_phy_addr_bits(),48));
			value|=UINT64_C(1)<<20; /* 16KiB, alongside baseline4KiB/64KiB, without LPA2. */
			break;
		case EFI_ARM64_ID_MMFR1:value=0;break;
		case EFI_ARM64_ID_ISAR0:
			/* Crypto, CRC, atomics, RDM, dot-product and half-precision execute
			 * natively. Do not advertise TME/RNG or unimplemented extensions. */
			__asm__ volatile("mrs %0, id_aa64isar0_el1":"=r"(value));
			value&=EFI_ARM64_ISAR0_NATIVE_MASK;
			break;
		case EFI_ARM64_ID_MMFR2:
			/* Match host ID-access syndromes, without advertising EL3 traps.
			 * Other fields retain baseline48-bit/BBM semantics. In particular,
			 * the fault-copy paths do not provide unaligned LSE2 atomicity. */
			__asm__ volatile("mrs %0,id_aa64mmfr2_el1":"=r"(value));
			value=(value>>EFI_ARM64_MMFR2_IDS_SHIFT)&15U?EFI_ARM64_ID_ACCESS_SYSTEM_TRAP:EFI_ARM64_ID_ACCESS_UNDEFINED;
			value<<=EFI_ARM64_MMFR2_IDS_SHIFT;
			break;
		case EFI_ARM64_ID_ISAR1:
			/* Stateless EL0 computations and barriers execute on the host.
			 * PAC requires private keys/control state; DPB, SPECRES, XS and
			 * LS64 need instruction/register handling we do not provide. */
			__asm__ volatile("mrs %0, id_aa64isar1_el1":"=r"(value));
			value&=EFI_ARM64_ISAR1_JSCVT_MASK|EFI_ARM64_ISAR1_FCMA_MASK|
				EFI_ARM64_ISAR1_FRINTTS_MASK|EFI_ARM64_ISAR1_SB_MASK|EFI_ARM64_ISAR1_BF16_MASK|
				EFI_ARM64_ISAR1_DGH_MASK|EFI_ARM64_ISAR1_I8MM_MASK;
			break;
		default:return false;
	}
read:
	if(target<ARRAY_SIZE(cpu->gregs))cpu->gregs[target]=value;
	cpu->elr+=sizeof(instruction);
	return true;
#else
	(void)image;
	(void)context;
	(void)instruction;
	(void)undefined;
	return false;
#endif
}

bool efi_execution_emulate_register(efi_execution*image,cpu_context*context){
	return emulate_register(image,context,false,NULL);
}

bool efi_execution_emulate_native_register(efi_execution*image,cpu_context*context){
	return emulate_register(image,context,true,NULL);
}

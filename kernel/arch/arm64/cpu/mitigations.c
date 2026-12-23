/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "arm64-mitigation"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<call.h>
#include<platform.h>
#include<smccc.h>
#include<kernel/core/log.h>
#include<kernel/core/feature.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/soc/cpu.h>
#include<mitigations.h>
#include<reference/current_el.h>
#include<reference/id_aa64pfr0.h>
#include<reference/sctlr.h>

#define MIDR_IMPLEMENTER(_midr) (((_midr)>>24)&0xffU)
#define MIDR_PART(_midr) (((_midr)>>4)&0xfffU)
#define ARM_IMPLEMENTER 0x41U
#define QCOM_IMPLEMENTER 0x51U
#define HISI_IMPLEMENTER 0x48U
#define AMPERE_IMPLEMENTER 0xc0U

#define ARM_PART_A35 0xd04U
#define ARM_PART_A53 0xd03U
#define ARM_PART_A57 0xd07U
#define ARM_PART_A72 0xd08U
#define ARM_PART_A73 0xd09U
#define ARM_PART_A55 0xd05U
#define ARM_PART_A76 0xd0bU
#define ARM_PART_A76AE 0xd0eU
#define ARM_PART_A77 0xd0dU
#define ARM_PART_A78 0xd41U
#define ARM_PART_A78AE 0xd42U
#define ARM_PART_A78C 0xd4bU
#define ARM_PART_A510 0xd46U
#define ARM_PART_A520 0xd80U
#define ARM_PART_A710 0xd47U
#define ARM_PART_A715 0xd4dU
#define ARM_PART_A720 0xd81U
#define ARM_PART_A720AE 0xd89U
#define ARM_PART_X1 0xd44U
#define ARM_PART_X1C 0xd4cU
#define ARM_PART_X2 0xd48U
#define ARM_PART_X3 0xd4eU
#define ARM_PART_N1 0xd0cU
#define ARM_PART_N2 0xd49U
#define ARM_PART_V1 0xd40U
#define ARM_PART_V2 0xd4fU
#define ARM_PART_BRAHMA_B53 0x100U
#define QCOM_PART_KRYO_2XX_GOLD 0x800U
#define QCOM_PART_KRYO_2XX_SILVER 0x801U
#define QCOM_PART_KRYO_3XX_SILVER 0x803U
#define QCOM_PART_KRYO_4XX_GOLD 0x804U
#define QCOM_PART_KRYO_4XX_SILVER 0x805U
#define HISI_PART_TSV110 0xd01U
#define HISI_PART_HIP09 0xd02U
#define AMPERE_PART_AMPERE1 0xac3U

#define SCTLR_DSSBS (1ULL<<44)
#define PSR_SSBS (1ULL<<12)

#define ENTRY_SPECTRE_V2 (1U<<0)
#define ENTRY_BHB_FIRMWARE (1U<<1)
#define ENTRY_BHB_INSN (1U<<2)
#define ENTRY_BHB_LOOP (1U<<3)
#define ENTRY_SSBD (1U<<4)

#define READ_ID(_reg) ({uint64_t _v;asm volatile("mrs %0, "#_reg:"=r"(_v));_v;})

extern void arm64_spectre_bhb_loop(unsigned count,bool sb);
extern void arm64_spectre_clearbhb(void);

typedef struct arm64_mitigation_cpu_state{
	arm64_mitigation_cpu_info info;
	unsigned entry;
}arm64_mitigation_cpu_state;

static arm64_mitigation_info mitigation_info;
static arm64_mitigation_cpu_state cpu_states[CPU_MAX_COUNT];
static spinlock mitigation_lock=spinlock_initiator;
static unsigned entry_mitigations;
static unsigned last_system_signature=~0U;
static bool detection_armed;

static bool cpu_part(uint64_t midr,unsigned implementer,unsigned part){
	return MIDR_IMPLEMENTER(midr)==implementer&&MIDR_PART(midr)==part;
}

static bool safe_spectre_v2_cpu(uint64_t midr){
	return cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A35)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A53)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A55)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_BRAHMA_B53)||
		cpu_part(midr,HISI_IMPLEMENTER,HISI_PART_TSV110)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_2XX_SILVER)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_3XX_SILVER)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_4XX_SILVER);
}

static bool safe_bhb_cpu(uint64_t midr){
	return cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A35)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A53)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A55)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A510)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A520)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_BRAHMA_B53)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_2XX_SILVER)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_3XX_SILVER)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_4XX_SILVER);
}

static bool safe_ssbd_cpu(uint64_t midr){
	return cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A35)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A53)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A55)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_3XX_SILVER)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_4XX_SILVER);
}

static bool safe_kpti_cpu(uint64_t midr){
	return cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A35)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A53)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A55)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A57)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A72)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_A73)||
		cpu_part(midr,ARM_IMPLEMENTER,ARM_PART_BRAHMA_B53)||
		cpu_part(midr,HISI_IMPLEMENTER,HISI_PART_TSV110)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_2XX_GOLD)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_2XX_SILVER)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_3XX_SILVER)||
		cpu_part(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_4XX_SILVER);
}

static bool cpu_in(uint64_t midr,unsigned implementer,unsigned part){
	return cpu_part(midr,implementer,part);
}

unsigned arm64_bhb_loop_count(uint64_t midr){
	if(cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_X3)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_V2))return 132;
	if(cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A715)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A720)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A720AE))return 38;
	if(cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A78)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A78AE)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A78C)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_X1)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_X1C)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A710)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_X2)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_N2)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_V1)||
		cpu_in(midr,HISI_IMPLEMENTER,HISI_PART_TSV110))return 32;
	if(cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A76)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A76AE)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A77)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_N1)||
		cpu_in(midr,QCOM_IMPLEMENTER,QCOM_PART_KRYO_4XX_GOLD)||
		cpu_in(midr,HISI_IMPLEMENTER,HISI_PART_HIP09))return 24;
	if(cpu_in(midr,AMPERE_IMPLEMENTER,AMPERE_PART_AMPERE1))return 11;
	if(cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A57)||
		cpu_in(midr,ARM_IMPLEMENTER,ARM_PART_A72))return 8;
	return 0;
}

arm64_bhb_mitigation arm64_bhb_mitigation_select(
	bool ecbhb,bool clearbhb,unsigned loop_count,bool firmware
){
	if(ecbhb)return ARM64_BHB_HARDWARE;
	if(clearbhb)return ARM64_BHB_CLEARBHB;
	if(loop_count)return ARM64_BHB_LOOP;
	if(firmware)return ARM64_BHB_FIRMWARE;
	return ARM64_BHB_NONE;
}

arm64_ssbd_mitigation arm64_ssbd_mitigation_select(bool ssbs,bool firmware){
	if(ssbs)return ARM64_SSBD_HARDWARE;
	if(firmware)return ARM64_SSBD_FIRMWARE;
	return ARM64_SSBD_NONE;
}

void arm64_mitigations_aggregate(
	const arm64_mitigation_cpu_info*cpus,size_t count,
	arm64_mitigation_info*info
){
	bool bhb_hardware=false,bhb_insn=false,bhb_loop=false;
	bool bhb_firmware=false,bhb_none=false;
	bool ssbd_hardware=false,ssbd_firmware=false,ssbd_none=false;
	if(!info)return;
	*info=(arm64_mitigation_info){
		.spectre_v2_mitigated=true,
		.bhb_mitigated=true,
		.ssbd_mitigated=true,
	};
	if(!cpus)return;
	for(size_t i=0;i<count;i++){
		const arm64_mitigation_cpu_info*cpu=&cpus[i];
		if(!cpu->detected)continue;
		info->cpu_count++;
		if(cpu->spectre_v2_affected){
			info->spectre_v2_affected=true;
			if(!cpu->spectre_v2_mitigated)
				info->spectre_v2_mitigated=false;
		}
		if(cpu->bhb_affected){
			info->bhb_affected=true;
			if(!cpu->bhb_mitigated)info->bhb_mitigated=false;
			switch(cpu->bhb){
				case ARM64_BHB_HARDWARE:bhb_hardware=true;break;
				case ARM64_BHB_CLEARBHB:bhb_insn=true;break;
				case ARM64_BHB_FIRMWARE:bhb_firmware=true;break;
				case ARM64_BHB_LOOP:
					bhb_loop=true;
					if(info->bhb_loop_count<cpu->bhb_loop_count)
						info->bhb_loop_count=cpu->bhb_loop_count;
					break;
				default:bhb_none=true;break;
			}
		}
		if(cpu->ssbd_affected){
			info->ssbd_affected=true;
			if(!cpu->ssbd_mitigated)info->ssbd_mitigated=false;
			switch(cpu->ssbd){
				case ARM64_SSBD_HARDWARE:ssbd_hardware=true;break;
				case ARM64_SSBD_FIRMWARE:ssbd_firmware=true;break;
				default:ssbd_none=true;break;
			}
		}
		if(cpu->kpti_required)info->kpti_required=true;
	}
	if(info->bhb_affected){
		if(bhb_none)info->bhb=ARM64_BHB_NONE;
		else if(bhb_loop)info->bhb=ARM64_BHB_LOOP;
		else if(bhb_firmware)info->bhb=ARM64_BHB_FIRMWARE;
		else if(bhb_insn)info->bhb=ARM64_BHB_CLEARBHB;
		else if(bhb_hardware)info->bhb=ARM64_BHB_HARDWARE;
	}
	if(info->ssbd_affected){
		if(ssbd_none)info->ssbd=ARM64_SSBD_NONE;
		else if(ssbd_firmware)info->ssbd=ARM64_SSBD_FIRMWARE;
		else if(ssbd_hardware)info->ssbd=ARM64_SSBD_HARDWARE;
	}
	info->initialized=info->cpu_count!=0;
}

static int32_t smccc_workaround(int function){
	arm_smccc_res result={.a0=SMCCC_RET_NOT_SUPPORTED};
	if(arm_smccc_1_1_invoke(ARM_SMCCC_ARCH_FEATURES_FUNC_ID,function,&result)==
		arm_call_method_unknown)return SMCCC_RET_NOT_SUPPORTED;
	return (int32_t)result.a0;
}

static bool workaround_unaffected(int32_t result){
	return result==SMCCC_ARCH_WORKAROUND_RET_UNAFFECTED||
		result==SMCCC_RET_NOT_REQUIRED;
}

static void detect_cpu(arm64_mitigation_cpu_info*info){
	uint64_t pfr0,pfr1,isar1,isar2,mmfr1;
	unsigned csv2,csv3;
	bool conduit,ecbhb,clearbhb,ssbs;
	unsigned loop_count;
	*info=(arm64_mitigation_cpu_info){0};
	info->midr=arm_read_midr();
	pfr0=READ_ID(id_aa64pfr0_el1);
	pfr1=READ_ID(id_aa64pfr1_el1);
	isar1=READ_ID(id_aa64isar1_el1);
	isar2=READ_ID(S3_0_C0_C6_2);
	mmfr1=READ_ID(id_aa64mmfr1_el1);
	csv2=(unsigned)((pfr0>>ID_AA64PFR0_CSV2_BIT_OFF)&0xfU);
	csv3=(unsigned)((pfr0>>ID_AA64PFR0_CSV3_BIT_OFF)&0xfU);
	info->sb=((isar1>>36)&0xfU)!=0;
	ecbhb=((mmfr1>>60)&0xfU)!=0;
	clearbhb=((isar2>>28)&0xfU)!=0;
	ssbs=((pfr1>>4)&0xfU)!=0;
	conduit=arm_smccc_1_1_get_conduit()!=arm_call_method_unknown;
	info->firmware_probed=conduit;
	info->wa1=conduit?smccc_workaround(ARM_SMCCC_ARCH_WORKAROUND_1):
		SMCCC_RET_NOT_SUPPORTED;
	info->wa2=conduit?smccc_workaround(ARM_SMCCC_ARCH_WORKAROUND_2):
		SMCCC_RET_NOT_SUPPORTED;
	info->wa3=conduit?smccc_workaround(ARM_SMCCC_ARCH_WORKAROUND_3):
		SMCCC_RET_NOT_SUPPORTED;

	info->spectre_v2_affected=csv2==0&&!safe_spectre_v2_cpu(info->midr);
	if(info->wa1==SMCCC_ARCH_WORKAROUND_RET_UNAFFECTED)
		info->spectre_v2_affected=false;
	info->spectre_v2_mitigated=!info->spectre_v2_affected||
		info->wa1==SMCCC_RET_SUCCESS;

	info->bhb_affected=csv2!=ID_AA64PFR0_CSV2_WITH_3&&
		!safe_bhb_cpu(info->midr);
	if(info->wa3==SMCCC_ARCH_WORKAROUND_RET_UNAFFECTED)
		info->bhb_affected=false;
	loop_count=arm64_bhb_loop_count(info->midr);
	info->bhb=arm64_bhb_mitigation_select(ecbhb,clearbhb,loop_count,
		info->wa3==SMCCC_RET_SUCCESS);
	info->bhb_loop_count=info->bhb==ARM64_BHB_LOOP?loop_count:0;
	info->bhb_mitigated=!info->bhb_affected||
		info->bhb!=ARM64_BHB_NONE;

	info->ssbd_affected=!safe_ssbd_cpu(info->midr);
	if(info->ssbd_affected&&workaround_unaffected(info->wa2))
		info->ssbd_affected=false;
	info->ssbd=info->ssbd_affected?arm64_ssbd_mitigation_select(
		ssbs,info->wa2==SMCCC_RET_SUCCESS):ARM64_SSBD_NONE;
	info->ssbd_mitigated=!info->ssbd_affected||
		info->ssbd!=ARM64_SSBD_NONE;

	info->kpti_required=csv3==ID_AA64PFR0_CSV3_UNIMPLEMENTED&&
		!safe_kpti_cpu(info->midr);
	info->detected=true;
}

static unsigned cpu_entry_flags(const arm64_mitigation_cpu_info*info){
	unsigned entry=0;
	if(info->spectre_v2_affected&&info->spectre_v2_mitigated)
		entry|=ENTRY_SPECTRE_V2;
	if(info->bhb_affected){
		if(info->bhb==ARM64_BHB_FIRMWARE){
			entry|=ENTRY_BHB_FIRMWARE;
			entry&=~ENTRY_SPECTRE_V2;
		}else if(info->bhb==ARM64_BHB_CLEARBHB)entry|=ENTRY_BHB_INSN;
		else if(info->bhb==ARM64_BHB_LOOP)entry|=ENTRY_BHB_LOOP;
	}
	if(info->ssbd_affected&&info->ssbd!=ARM64_SSBD_NONE)entry|=ENTRY_SSBD;
	return entry;
}

static void feature_state(const char*id,bool affected,bool mitigated){
	cpu_feature*feature=cpu_feature_lookup_by_id(id);
	if(!feature)return;
	cpu_feature_set_status(feature,!affected?CPU_FEAT_NOT_SUPPORTED:
		mitigated?CPU_FEAT_ENABLED:CPU_FEAT_BROKEN);
}

static unsigned system_signature(const arm64_mitigation_info*info){
	unsigned signature=0;
	signature|=info->spectre_v2_affected?1U<<0:0;
	signature|=info->spectre_v2_mitigated?1U<<1:0;
	signature|=info->bhb_affected?1U<<2:0;
	signature|=info->bhb_mitigated?1U<<3:0;
	signature|=info->ssbd_affected?1U<<4:0;
	signature|=info->ssbd_mitigated?1U<<5:0;
	signature|=info->kpti_required?1U<<6:0;
	signature|=(unsigned)info->bhb<<7;
	signature|=(unsigned)info->ssbd<<10;
	signature|=(info->bhb_loop_count&0xffU)<<16;
	return signature;
}

static const char*bhb_name(arm64_bhb_mitigation bhb){
	switch(bhb){
		case ARM64_BHB_HARDWARE:return "hardware clear";
		case ARM64_BHB_CLEARBHB:return "clear instruction";
		case ARM64_BHB_FIRMWARE:return "firmware workaround 3";
		case ARM64_BHB_LOOP:return "branch loop";
		default:return "vulnerable";
	}
}

static const char*ssbd_name(arm64_ssbd_mitigation ssbd){
	switch(ssbd){
		case ARM64_SSBD_HARDWARE:return "hardware SSBS";
		case ARM64_SSBD_FIRMWARE:return "firmware workaround 2";
		default:return "vulnerable";
	}
}

static void log_system_state(const arm64_mitigation_info*info){
	log_info("Spectre-v2: %s",!info->spectre_v2_affected?"not affected":
		info->spectre_v2_mitigated?"firmware workaround 1":"vulnerable");
	log_info("Spectre-BHB: %s",!info->bhb_affected?"not affected":
		bhb_name(info->bhb));
	log_info("Spectre-v4: %s",!info->ssbd_affected?"not affected":
		ssbd_name(info->ssbd));
	if (info->kpti_required)
		log_warn("KPTI is required but this kernel has no EL0 page-table isolation");
}

static void log_cpu_state(const arm64_mitigation_cpu_info*info,unsigned index){
	log_debug("CPU %u mitigation: MIDR %08llx v2=%s bhb=%s loop=%u v4=%s kpti=%s",
		index,(unsigned long long)info->midr,
		!info->spectre_v2_affected?"not affected":
			info->spectre_v2_mitigated?"mitigated":"vulnerable",
		!info->bhb_affected?"not affected":bhb_name(info->bhb),
		info->bhb_loop_count,
		!info->ssbd_affected?"not affected":ssbd_name(info->ssbd),
		info->kpti_required?"required":"not required");
	if(info->firmware_probed)
		log_debug("CPU %u SMCCC workarounds: WA1=%d WA2=%d WA3=%d",
			index,info->wa1,info->wa2,info->wa3);
}

static bool merge_cpu_state(
	size_t index,arm64_mitigation_cpu_info*info,unsigned entry,
	arm64_mitigation_info*snapshot
){
	arm64_mitigation_cpu_info cpus[CPU_MAX_COUNT];
	arm64_mitigation_info merged;
	unsigned flags=0,count=0,signature;
	bool changed;
	spinlock_lock(&mitigation_lock);
	cpu_states[index].info=*info;
	__atomic_store_n(&cpu_states[index].entry,entry,__ATOMIC_RELEASE);
	for(size_t i=0;i<CPU_MAX_COUNT;i++){
		if(!cpu_states[i].info.detected)continue;
		cpus[count++]=cpu_states[i].info;
		flags|=cpu_states[i].entry;
	}
	arm64_mitigations_aggregate(cpus,count,&merged);
	merged.initialized=count!=0;
	mitigation_info=merged;
	__atomic_store_n(&entry_mitigations,flags,__ATOMIC_RELEASE);
	signature=system_signature(&merged);
	changed=signature!=last_system_signature;
	last_system_signature=signature;
	feature_state("spectre-v2",merged.spectre_v2_affected,
		merged.spectre_v2_mitigated);
	feature_state("bhb-mitigation",merged.bhb_affected,
		merged.bhb_mitigated);
	feature_state("ssbd",merged.ssbd_affected,merged.ssbd_mitigated);
	feature_state("kpti",merged.kpti_required,false);
	*snapshot=merged;
	spinlock_unlock(&mitigation_lock);
	return changed;
}

static void apply_cpu_ssbd(const arm64_mitigation_cpu_info*info){
	if(info->ssbd==ARM64_SSBD_HARDWARE){
		sctlr_data sctlr=arm_read_sctlr();
		sctlr.value&=~SCTLR_DSSBS;
		arm_write_sctlr(sctlr);
		mem_barrier();
		asm volatile(".inst 0xd503403f":::"memory");
	}else if(info->ssbd==ARM64_SSBD_FIRMWARE)
		arm_smccc_1_1_invoke(ARM_SMCCC_ARCH_WORKAROUND_2,true,NULL);
}

void arm64_mitigations_init(void){
	bool expected=false;
	if(!__atomic_compare_exchange_n(&detection_armed,&expected,true,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return;
	arm64_mitigations_cpu_init();
}

void arm64_mitigations_cpu_init(void){
	arm64_mitigation_cpu_info info;
	arm64_mitigation_info snapshot;
	cpu*current;
	uintn_t flags;
	unsigned entry;
	if(!__atomic_load_n(&detection_armed,__ATOMIC_ACQUIRE))return;
	flags=irq_save();
	current=cpu_get_current();
	if(!current||current->index>=CPU_MAX_COUNT){
		irq_restore(flags);
		return;
	}
	detect_cpu(&info);
	entry=cpu_entry_flags(&info);
	apply_cpu_ssbd(&info);
	log_cpu_state(&info,current->index);
	if(merge_cpu_state(current->index,&info,entry,&snapshot))
		log_system_state(&snapshot);
	irq_restore(flags);
}

bool arm64_mitigation_cpu_get(size_t index,arm64_mitigation_cpu_info*info){
	bool found=false;
	if(!info||index>=CPU_MAX_COUNT)return false;
	spinlock_lock(&mitigation_lock);
	if(cpu_states[index].info.detected){
		*info=cpu_states[index].info;
		found=true;
	}
	spinlock_unlock(&mitigation_lock);
	return found;
}

const arm64_mitigation_info*arm64_mitigation_get(void){
	return &mitigation_info;
}

void arm64_spectre_entry(uint64_t*spsr){
	cpu*current=cpu_get_current();
	unsigned flags;
	if(!__atomic_load_n(&entry_mitigations,__ATOMIC_ACQUIRE))return;
	if(!current||current->index>=CPU_MAX_COUNT)return;
	flags=__atomic_load_n(&cpu_states[current->index].entry,__ATOMIC_ACQUIRE);
	if(!flags)return;
	if((flags&ENTRY_SSBD)&&spsr)*spsr&=~PSR_SSBS;
	if(flags&ENTRY_BHB_FIRMWARE)
		arm_smccc_1_1_invoke(ARM_SMCCC_ARCH_WORKAROUND_3,NULL);
	else if(flags&ENTRY_SPECTRE_V2)
		arm_smccc_1_1_invoke(ARM_SMCCC_ARCH_WORKAROUND_1,NULL);
	if(flags&ENTRY_BHB_INSN)arm64_spectre_clearbhb();
	if(flags&ENTRY_BHB_LOOP)arm64_spectre_bhb_loop(
		cpu_states[current->index].info.bhb_loop_count,
		cpu_states[current->index].info.sb);
}

void arm64_spectre_exit(uint64_t*spsr){
	cpu*current=cpu_get_current();
	unsigned flags;
	if(!__atomic_load_n(&entry_mitigations,__ATOMIC_ACQUIRE))return;
	if(!current||current->index>=CPU_MAX_COUNT)return;
	flags=__atomic_load_n(&cpu_states[current->index].entry,__ATOMIC_ACQUIRE);
	if((flags&ENTRY_SSBD)&&spsr)*spsr&=~PSR_SSBS;
}

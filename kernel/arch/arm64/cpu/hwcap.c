/*
 * The instruction set extensions handed to programs as AT_HWCAP and
 * AT_HWCAP2, with Linux's bit numbers. Each CPU reads its ID registers as it
 * comes up and keeps only what every CPU so far has, so a program may use
 * whatever it is told on whichever CPU it runs.
 *
 * SVE uses a 128-bit vector length. SME state is not supported.
 */
#define TAG "hwcap"
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<platform.h>
#include<crc.h>
#include<asm/hwcap.h>
#include<kernel/core/feature.h>
#include <reference/cpacr.h>
#include<reference/id_aa64pfr0.h>

static uint64_t hwcap,hwcap2;
static bool hwcap_noted;

static inline unsigned id_field(uint64_t reg,unsigned shift){return (unsigned)(reg>>shift)&0xfU;}

#define READ_ID(_reg) ({uint64_t _v;asm volatile("mrs %0, "#_reg:"=r"(_v));_v;})

static void hwcap_read(uint64_t*cap,uint64_t*cap2){
	uint64_t pfr0=READ_ID(id_aa64pfr0_el1);
	uint64_t isar0=READ_ID(id_aa64isar0_el1);
	uint64_t isar1=READ_ID(id_aa64isar1_el1);
	unsigned fp=id_field(pfr0,16),asimd=id_field(pfr0,20);
	uint64_t c=0,c2=0;
	// 0xf in the FP and AdvSIMD fields means not implemented, 1 adds half precision
	if(fp!=0xfU)c|=HWCAP_FP;
	if(fp==1U)c|=HWCAP_FPHP;
	if(asimd!=0xfU)c|=HWCAP_ASIMD;
	if(asimd==1U)c|=HWCAP_ASIMDHP;
	if(id_field(pfr0,32)==ID_AA64PFR0_SVE_IMPLEMENTED&&
		cpu_feature_is_available_by_id("sve-user"))c|=HWCAP_SVE;
	if(c&HWCAP_SVE){
		uint64_t zfr0=READ_ID(S3_0_C0_C4_4);
		if(id_field(zfr0,0)>=1U)c2|=HWCAP2_SVE2;
	}
	if(id_field(isar0,4)>=1U)c|=HWCAP_AES;
	if(id_field(isar0,4)>=2U)c|=HWCAP_PMULL;
	if(id_field(isar0,8)>=1U)c|=HWCAP_SHA1;
	if(id_field(isar0,12)>=1U)c|=HWCAP_SHA2;
	if(id_field(isar0,12)>=2U)c|=HWCAP_SHA512;
	if(id_field(isar0,16)>=1U)c|=HWCAP_CRC32;
	if(id_field(isar0,20)>=2U)c|=HWCAP_ATOMICS;
	if(id_field(isar0,28)>=1U)c|=HWCAP_ASIMDRDM;
	if(id_field(isar0,32)>=1U)c|=HWCAP_SHA3;
	if(id_field(isar0,36)>=1U)c|=HWCAP_SM3;
	if(id_field(isar0,40)>=1U)c|=HWCAP_SM4;
	if(id_field(isar0,44)>=1U)c|=HWCAP_ASIMDDP;
	if(id_field(isar0,48)>=1U)c|=HWCAP_ASIMDFHM;
	if(id_field(isar0,52)>=1U)c|=HWCAP_FLAGM;
	if(id_field(isar0,52)>=2U)c2|=HWCAP2_FLAGM2;
	if(id_field(isar0,60)>=1U)c2|=HWCAP2_RNG;
	if(id_field(isar1,0)>=1U)c|=HWCAP_DCPOP;
	if(id_field(isar1,0)>=2U)c2|=HWCAP2_DCPODP;
	if(id_field(isar1,12)>=1U)c|=HWCAP_JSCVT;
	if(id_field(isar1,16)>=1U)c|=HWCAP_FCMA;
	if(id_field(isar1,20)>=1U)c|=HWCAP_LRCPC;
	if(id_field(isar1,20)>=2U)c|=HWCAP_ILRCPC;
	if(id_field(isar1,32)>=1U)c2|=HWCAP2_FRINT;
	if(id_field(isar1,36)>=1U)c|=HWCAP_SB;
	if(id_field(isar1,44)>=1U)c2|=HWCAP2_BF16;
	if(id_field(isar1,52)>=1U)c2|=HWCAP2_I8MM;
	*cap=c,*cap2=c2;
}

/* The boot CPU notes itself before any secondary starts; secondaries only take bits away. */
void arm_hwcap_note(void){
	uint64_t c,c2;
	hwcap_read(&c,&c2);
	/* Ensure secondary CPUs also un-trap EL1 SVE and pin ZCR_EL1 to 128-bit VL. */
	if (c & HWCAP_SVE) {
		cpacr_data cpacr = arm_read_cpacr_el1();
		if (cpacr.ZEN != CPACR_4BIT_TRAP_EL0 &&
		    cpacr.ZEN != CPACR_4BIT_NO_TRAPPED) {
			cpacr.ZEN = CPACR_4BIT_TRAP_EL0;
			arm_write_cpacr_el1(cpacr);
		}
		asm volatile(".arch_extension sve\n\tmsr zcr_el1, xzr\n\tisb");
	}
	if(!__atomic_load_n(&hwcap_noted,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&hwcap,c,__ATOMIC_RELAXED);
		__atomic_store_n(&hwcap2,c2,__ATOMIC_RELAXED);
		__atomic_store_n(&hwcap_noted,true,__ATOMIC_RELEASE);
		return;
	}
	__atomic_and_fetch(&hwcap,c,__ATOMIC_RELAXED);
	__atomic_and_fetch(&hwcap2,c2,__ATOMIC_RELAXED);
}

uint64_t arm_hwcap(void){return __atomic_load_n(&hwcap,__ATOMIC_RELAXED);}

uint64_t arm_hwcap2(void){return __atomic_load_n(&hwcap2,__ATOMIC_RELAXED);}

/* Before the boot CPU is noted this is false, and CRCs use the table. */
bool __libc_cpu_has_crc32(void){return (arm_hwcap()&HWCAP_CRC32)!=0;}

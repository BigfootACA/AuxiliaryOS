/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A stable AArch64 guest view; optional state is exposed only when owned. */

#include<arch/arm64/virt-cpu.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<reference/esr.h>
#include<errno.h>
#include<stdlib.h>

#define NIBBLE(_shift) (UINT64_C(15)<<(_shift))
#define LEGACY_ID(_crm,_op2) ARM64_CPU_SYSREG(3,0,0,_crm,_op2)

static const uint16_t ids[]={
	GUEST_MIDR,GUEST_REVIDR,GUEST_CTR,GUEST_CLIDR,GUEST_DCZID,GUEST_AIDR,
	LEGACY_ID(1,0),LEGACY_ID(1,1),LEGACY_ID(1,2),LEGACY_ID(1,3),
	LEGACY_ID(1,4),LEGACY_ID(1,5),LEGACY_ID(1,6),LEGACY_ID(1,7),
	LEGACY_ID(2,0),LEGACY_ID(2,1),LEGACY_ID(2,2),LEGACY_ID(2,3),
	LEGACY_ID(2,4),LEGACY_ID(2,5),LEGACY_ID(2,6),LEGACY_ID(2,7),
	LEGACY_ID(3,0),LEGACY_ID(3,1),LEGACY_ID(3,2),LEGACY_ID(3,6),
	GUEST_PFR0,GUEST_PFR1,GUEST_PFR2,GUEST_ZFR0,GUEST_SMFR0,
	GUEST_DFR0,GUEST_DFR1,GUEST_DFR2,GUEST_AFR0,GUEST_AFR1,
	GUEST_ISAR0,GUEST_ISAR1,GUEST_ISAR2,GUEST_ISAR3,
	GUEST_MMFR0,GUEST_MMFR1,GUEST_MMFR2,GUEST_MMFR3,GUEST_MMFR4,
};

struct arm64_guest_cpu{
	spinlock lock;
	uint64_t values[ARRAY_SIZE(ids)];
	uint64_t limits[ARRAY_SIZE(ids)];
	uint32_t caches[14];
	uint16_t cache_mask;
};

static int index_of(uint16_t reg){
	for(unsigned i=0;i<ARRAY_SIZE(ids);i++)if(ids[i]==reg)return i;
	return -1;
}

static void set(arm64_guest_cpu*model,uint16_t reg,uint64_t value){
	int index=index_of(reg);
	if(index>=0)model->values[index]=model->limits[index]=value;
}

static unsigned pa_width(unsigned encoding){
	static const unsigned widths[]={32,36,40,42,44,48,52,56};
	return encoding<ARRAY_SIZE(widths)?widths[encoding]:32;
}

arm64_guest_cpu*arm64_guest_cpu_create(unsigned ipa_bits,bool gic_sysregs){
	if(ipa_bits<32||ipa_bits>48)EPRET(EINVAL);
	arm64_guest_cpu*model=zalloc(sizeof(*model));
	if(!model)return NULL;
	spinlock_init(&model->lock);
	uint64_t value,clidr;
	__asm__ volatile("mrs %0,midr_el1":"=r"(value));
	set(model,GUEST_MIDR,value);
	__asm__ volatile("mrs %0,revidr_el1":"=r"(value));
	set(model,GUEST_REVIDR,value);
	__asm__ volatile("mrs %0,ctr_el0":"=r"(value));
	set(model,GUEST_CTR,value);
	__asm__ volatile("mrs %0,dczid_el0":"=r"(value));
	set(model,GUEST_DCZID,value);
	__asm__ volatile("mrs %0,clidr_el1":"=r"(clidr));
	set(model,GUEST_CLIDR,clidr);
	/* EL0/EL1 are AArch64-only. FP/ASIMD baseline needs only the owned Q bank.
	 * SVE/SME, MTE, PAuth, PMU/debug and higher exception levels stay absent. */
	set(model,GUEST_PFR0,UINT64_C(0x11)|(gic_sysregs?UINT64_C(1)<<24:0));
	__asm__ volatile("mrs %0,id_aa64isar0_el1":"=r"(value));
	uint64_t isar0=NIBBLE(4)|NIBBLE(8)|NIBBLE(12)|NIBBLE(16)|NIBBLE(20)|
		NIBBLE(28)|NIBBLE(32)|NIBBLE(36)|NIBBLE(40)|NIBBLE(44);
	value&=isar0;
	if(((value>>20)&15)>2)value=(value&~NIBBLE(20))|(UINT64_C(2)<<20);
	set(model,GUEST_ISAR0,value);
	__asm__ volatile("mrs %0,id_aa64isar1_el1":"=r"(value));
	set(model,GUEST_ISAR1,value&(NIBBLE(12)|NIBBLE(16)|NIBBLE(20)|NIBBLE(36)));
	__asm__ volatile("mrs %0,id_aa64mmfr0_el1":"=r"(value));
	unsigned maximum=MIN(ipa_bits,pa_width(value&15)),encoding=0;
	while(encoding<5&&pa_width(encoding+1)<=maximum)encoding++;
	/* Keep ASID/endian capability, expose only the implemented4K guest ABI.
	 * TGran16=0 and TGran64=15 denote unsupported; TGran4=0 is supported. */
	value=(value&(NIBBLE(4)|NIBBLE(8)|NIBBLE(16)))|encoding|(UINT64_C(15)<<24);
	set(model,GUEST_MMFR0,value);
	uintn_t flags=irq_save();
	uint64_t saved,mmfr2;
	__asm__ volatile("mrs %0,id_aa64mmfr2_el1":"=r"(mmfr2));
	__asm__ volatile("mrs %0,csselr_el1":"=r"(saved));
	for(unsigned selector=0;selector<14;selector++){
		unsigned type=(clidr>>((selector/2)*3))&7;
		bool present=selector&1?(type==1||type==3):(type>=2&&type<=4);
		if(!present)continue;
		__asm__ volatile("msr csselr_el1,%1; isb; mrs %0,ccsidr_el1":"=r"(value):"r"((uint64_t)selector):"memory");
		if((mmfr2>>20)&15){
			uint64_t ways=MIN((value>>3)&0x1fffff,UINT64_C(0x3ff));
			uint64_t sets=MIN((value>>32)&0xffffff,UINT64_C(0x7fff));
			value=(value&7)|(ways<<3)|(sets<<13);
		}
		model->caches[selector]=(uint32_t)value;
		model->cache_mask|=1U<<selector;
	}
	__asm__ volatile("msr csselr_el1,%0; isb"::"r"(saved):"memory");
	irq_restore(flags);
	return model;
}

void arm64_guest_cpu_destroy(arm64_guest_cpu*model){
	free(model);
}

void arm64_guest_cpu_set_debug_id(arm64_guest_cpu*model,uint64_t id){
	uintn_t flags=spinlock_lock_irqsave(&model->lock);
	set(model,GUEST_DFR0,id);
	spinlock_unlock_irqrestore(&model->lock,flags);
}

void arm64_guest_cpu_set_pmu_id(arm64_guest_cpu*model,bool available){
	uintn_t flags=spinlock_lock_irqsave(&model->lock);
	int index=index_of(GUEST_DFR0);
	if(index>=0){
		/* PMUVer=IMP with PMCR.N=0 describes the owned cycle counter
		 * without advertising programmable event counters. A host
		 * without FEAT_PMUv3 must keep PMUVer=NI so every PMU trap
		 * becomes UNDEFINED in the guest.
		 */
		uint64_t value=model->values[index]&~(UINT64_C(15)<<8);
		if(available)value|=UINT64_C(1)<<8;
		model->values[index]=value;
		model->limits[index]=value;
	}
	spinlock_unlock_irqrestore(&model->lock,flags);
}

unsigned arm64_guest_cpu_reg_count(void){
	return ARRAY_SIZE(ids);
}

uint16_t arm64_guest_cpu_reg_id(unsigned index){
	return index<ARRAY_SIZE(ids)?ids[index]:0;
}

int arm64_guest_cpu_read(arm64_guest_cpu*model,uint16_t reg,uint64_t*value){
	if(!model||!value)return EINVAL;
	int index=index_of(reg);
	if(index<0)return ENOENT;
	uintn_t flags=spinlock_lock_irqsave(&model->lock);
	*value=model->values[index];
	spinlock_unlock_irqrestore(&model->lock,flags);
	return 0;
}

int arm64_guest_cpu_write(arm64_guest_cpu*model,uint16_t reg,uint64_t value){
	if(!model)return EINVAL;
	int index=index_of(reg);
	if(index<0)return ENOENT;
	uintn_t flags=spinlock_lock_irqsave(&model->lock);
	uint64_t limit=model->limits[index],mask=0;
	if(reg==GUEST_ISAR0||reg==GUEST_ISAR1)mask=UINT64_MAX;
	else if(reg==GUEST_PFR0)mask=NIBBLE(24);
	else if(reg==GUEST_MMFR0)mask=NIBBLE(0)|NIBBLE(4)|NIBBLE(8)|NIBBLE(16);
	int result=0;
	if((value^limit)&~mask)result=EINVAL;
	for(unsigned shift=0;!result&&shift<64;shift+=4)if((mask>>shift)&15){
		if(((value>>shift)&15)>((limit>>shift)&15))result=E2BIG;
	}
	/* FEAT_LSE is encoded as2;1 is reserved, not a reduced feature set. */
	if(reg==GUEST_ISAR0&&((value>>20)&15)==1)result=EINVAL;
	if(reg==GUEST_MMFR0&&((value>>4)&15)==1)result=EINVAL;
	if(!result)model->values[index]=value;
	spinlock_unlock_irqrestore(&model->lock,flags);
	return result;
}

unsigned arm64_guest_cpu_cache_count(arm64_guest_cpu*model){
	return (unsigned)__builtin_popcount(model->cache_mask);
}

int arm64_guest_cpu_cache_selector(arm64_guest_cpu*model,unsigned index,unsigned*selector){
	if(!model||!selector)return EINVAL;
	for(unsigned i=0;i<14;i++)if(model->cache_mask&(1U<<i)){
		if(!index){
			*selector=i;
			return 0;
		}
		index--;
	}
	return ENOENT;
}

int arm64_guest_cpu_cache(arm64_guest_cpu*model,unsigned selector,uint32_t*value,bool write){
	if(!model||!value)return EINVAL;
	if(selector>=14||!(model->cache_mask&(1U<<selector)))return ENOENT;
	uintn_t flags=spinlock_lock_irqsave(&model->lock);
	if(write)model->caches[selector]=*value;else *value=model->caches[selector];
	spinlock_unlock_irqrestore(&model->lock,flags);
	return 0;
}

arm64_guest_cache_kind arm64_guest_cache_classify(uint16_t reg){
	switch(reg){
		case ARM64_CPU_SYSREG(1,0,7,6,1): /* DC IVAC */
		case ARM64_CPU_SYSREG(1,3,7,10,1): /* DC CVAC */
		case ARM64_CPU_SYSREG(1,3,7,11,1): /* DC CVAU */
		case ARM64_CPU_SYSREG(1,3,7,14,1): /* DC CIVAC */
			return GUEST_CACHE_DATA_VA;
		case ARM64_CPU_SYSREG(1,3,7,5,1): /* IC IVAU */
			return GUEST_CACHE_INSTRUCTION_VA;
		case ARM64_CPU_SYSREG(1,0,7,6,2): /* DC ISW */
		case ARM64_CPU_SYSREG(1,0,7,10,2): /* DC CSW */
		case ARM64_CPU_SYSREG(1,0,7,14,2): /* DC CISW */
			return GUEST_CACHE_DATA_ALL;
		case ARM64_CPU_SYSREG(1,0,7,5,0): /* IC IALLU */
		case ARM64_CPU_SYSREG(1,0,7,1,0): /* IC IALLUIS */
			return GUEST_CACHE_INSTRUCTION_ALL;
		default:return GUEST_CACHE_NONE;
	}
}

arm64_guest_cache_kind arm64_guest_exit_cache_kind(arm64_native_exit_reason reason,uint64_t esr){
	if(reason!=NATIVE_EXIT_SYSREG||(esr&1)||((esr>>26)&63U)!=ESR_EC_TRAP_SYS_REG_INS)return GUEST_CACHE_NONE;
	uint16_t reg=ARM64_CPU_SYSREG((esr>>20)&3,(esr>>14)&7,(esr>>10)&15,(esr>>1)&15,(esr>>17)&7);
	return arm64_guest_cache_classify(reg);
}

int arm64_guest_cpu_access(arm64_guest_cpu*model,arm64_native_state*state,uint16_t reg,uint64_t*value,bool write){
	if(!model||!state||!value)return EINVAL;
	/* Native exit retires authorized backing; never apply guest set/way
	 * operands to physical host caches. */
	if(write&&arm64_guest_cache_classify(reg)!=GUEST_CACHE_NONE)return 0;
	if(reg==GUEST_CCSIDR){
		if(write)return EACCES;
		uint32_t cache=0;
		arm64_guest_cpu_cache(model,state->sys[NATIVE_CSSELR]&15,&cache,false);
		*value=cache;
		return 0;
	}
	int result=arm64_guest_cpu_read(model,reg,value);
	if(!result){
		if(write)return EACCES;
		if(reg==GUEST_DCZID&&(state->pstate&31)==ARM64_NATIVE_PSTATE_EL0&&!(state->sys[NATIVE_SCTLR]&(UINT64_C(1)<<14)))*value|=16;
		return 0;
	}
	if((reg&0xffc0)==ARM64_CPU_SYSREG(3,0,0,0,0)&&((reg>>3)&15)>=1&&((reg>>3)&15)<=7){
		if(write)return EACCES;
		*value=0;
		return 0;
	}
	return ENOENT;
}

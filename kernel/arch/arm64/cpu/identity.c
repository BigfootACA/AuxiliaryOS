/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<platform.h>
#include<cpu-identity.h>
#include<kernel/core/irq.h>
#include<kernel/soc/cpu.h>

static arm_cpu_identity identities[ARM_CPU_IDENTITY_MAX];
static bool noted[ARM_CPU_IDENTITY_MAX];

#define READ_ID(_reg) ({uint64_t _v;asm volatile("mrs %0, "#_reg:"=r"(_v));_v;})

static void read_cache(arm_cpu_cache*cache,unsigned selector,bool wide){
	uint64_t value;
	asm volatile("msr csselr_el1, %1; isb; mrs %0, ccsidr_el1":"=r"(value):"r"((uint64_t)selector):"memory");
	cache->line=1U<<((value&7U)+4U);
	if(wide){
		cache->ways=(uint32_t)((value>>3)&0x1fffffU)+1U;
		cache->sets=(uint32_t)((value>>32)&0xffffffU)+1U;
	}else{
		cache->ways=(uint32_t)((value>>3)&0x3ffU)+1U;
		cache->sets=(uint32_t)((value>>13)&0x7fffU)+1U;
	}
}

void arm_cpu_identity_note(void){
	cpu*current=cpu_get_current();
	arm_cpu_identity identity={0};
	if(!current||current->index>=ARM_CPU_IDENTITY_MAX)return;
	identity.midr=READ_ID(midr_el1);
	identity.mpidr=READ_ID(mpidr_el1);
	uint64_t clidr=READ_ID(clidr_el1),mmfr2=READ_ID(id_aa64mmfr2_el1),saved=READ_ID(csselr_el1);
	bool wide=((mmfr2>>20)&0xfU)!=0;
	uintn_t flags=irq_save();
	for(unsigned level=0;level<7;level++){
		unsigned type=(clidr>>(level*3))&7U;
		if(!type||type>4)break;
		if(type==1||type==3){
			arm_cpu_cache*cache=&identity.caches[identity.cache_count++];
			cache->level=(uint8_t)(level+1),cache->kind=ARM_CPU_CACHE_INSTRUCTION;
			read_cache(cache,level<<1|1U,wide);
		}
		if(type>=2){
			arm_cpu_cache*cache=&identity.caches[identity.cache_count++];
			cache->level=(uint8_t)(level+1),cache->kind=type==4?ARM_CPU_CACHE_UNIFIED:ARM_CPU_CACHE_DATA;
			read_cache(cache,level<<1,wide);
		}
	}
	asm volatile("msr csselr_el1, %0; isb"::"r"(saved):"memory");
	irq_restore(flags);
	identities[current->index]=identity;
	__atomic_store_n(&noted[current->index],true,__ATOMIC_RELEASE);
}

bool arm_cpu_identity_get(size_t index,arm_cpu_identity*identity){
	if(index>=ARM_CPU_IDENTITY_MAX||!__atomic_load_n(&noted[index],__ATOMIC_ACQUIRE))return false;
	*identity=identities[index];
	return true;
}

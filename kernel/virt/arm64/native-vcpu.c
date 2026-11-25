/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Owned native CPU execution, independent of EFI and frontends. */

#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp-space.h>
#include<arch/arm64/hyp-timer.h>
#include<arch/arm64/virt-stage2.h>
#include<arch/arm64/virt-cpu.h>
#include<arch/arm64/virt-fault.h>
#include<arch/arm64/platform.h>
#include<kernel/time/clockevent.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<kernel/task/sync.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"../../arch/arm64/cpu/hyp-vcpu.h"
#include"native-objects.h"

#define NATIVE_VMID_COUNT 256
#define NATIVE_INITIAL_SCTLR UINT64_C(0x30d00800)
#define NATIVE_INITIAL_CPACR (UINT64_C(3)<<20)
#define NATIVE_SCTLR_M (UINT64_C(1)<<0)
#define NATIVE_SCTLR_C (UINT64_C(1)<<2)
#define NATIVE_SCTLR_I (UINT64_C(1)<<12)
#define NATIVE_ICACHE_FULL_THRESHOLD (1U<<20)

typedef enum native_timer_level{
	NATIVE_LEVEL_VIRTUAL=1U<<0,
	NATIVE_LEVEL_PHYSICAL=1U<<1,
}native_timer_level;

typedef enum native_nv_encoding{
	NATIVE_NV_BASE=NID_MMFR2_NV_BASE,
	NATIVE_NV2=NID_MMFR2_NV2,
}native_nv_encoding;

virt_engine_kind arm64_native_engine_kind(void){
	return arm64_host_is_vhe()?VIRT_ENGINE_ARM64_VHE:VIRT_ENGINE_ARM64_NVHE;
}

bool arm64_native_has_nv_el2(void){
	hyp_info info;
	if(hyp_get_info(&info)||!(info.features&HYP_FEATURE_NV_EL2))return false;
	uint64_t mmfr2;
	__asm__ volatile("mrs %0,id_aa64mmfr2_el1":"=r"(mmfr2));
	native_nv_encoding nv=(mmfr2>>NID_MMFR2_NV_SHIFT)&15;
	return nv==NATIVE_NV_BASE||nv==NATIVE_NV2;
}

bool arm64_native_has_nv_fault_traps(void){
	hyp_info info;
	if(!arm64_native_has_nv_el2()||hyp_get_info(&info)||!(info.features&HYP_FEATURE_NV_FAULT_TRAPS))return false;
	uint64_t mmfr0,pfr0;
	__asm__ volatile("mrs %0,id_aa64mmfr0_el1; mrs %1,id_aa64pfr0_el1":"=r"(mmfr0),"=r"(pfr0));
	unsigned fgt=(mmfr0>>NID_MMFR0_FGT_SHIFT)&15;
	/* Do not access FGT controls if an unrepresented EL3 permission can
	 * make those accesses trap or become UNDEFINED (DDI0487M.c D24). */
	return !((pfr0>>NID_PFR0_EL3_SHIFT)&15)&&(fgt==NID_MMFR0_FGT_BASE||fgt==NID_MMFR0_FGT2);
}

static spinlock vmid_lock=spinlock_initiator;
static uint64_t vmids[NATIVE_VMID_COUNT/64]={1};
static mutex timer_lock=mutex_initiator("native-hyp-timer");
static unsigned timer_irq=IRQ_SPURIOUS;
static unsigned virtual_timer_irq=IRQ_SPURIOUS;

static bool late_timer_interrupt(unsigned irq,void*argument){
	(void)argument;
	if(irq!=timer_irq)return false;
	/* A level PPI can remain pending when an EL2 deadline returns to EL1. */
	hyp_call_data ack={.req={.id=HYP_CALL_TIMER_ACK}};
	return hyp_call(&ack)&&!ack.res.error;
}

static int native_ready(void){
	hyp_info info;
	if(hyp_get_info(&info))return ENOTSUP;
	if(!(info.features&HYP_FEATURE_VCPU))return ENOTSUP;
	if((info.hcr&(UINT64_C(1)<<34))&&!arm64_host_is_vhe())return ENOTSUP;
	/* MPAM needs a resource-control trap bank before untrusted EL1 entry. */
	uint64_t pfr0,pfr1;
	__asm__ volatile("mrs %0,id_aa64pfr0_el1; mrs %1,id_aa64pfr1_el1":"=r"(pfr0),"=r"(pfr1));
	if(((pfr0>>40)&15)||((pfr1>>16)&15))return ENOTSUP;
	if(!irq_is_ready())return EPROBE_DEFER;
	int result=mutex_lock(&timer_lock);
	if(result)return result;
	if(timer_irq==IRQ_SPURIOUS){
		unsigned irq;
		irq_type type;
		result=arm64_hyp_timer_get_irq(&irq,&type);
		if(!result&&type!=IRQ_TYPE_NONE){
			result=irq_set_type(irq,type);
			if(result==ENOTSUP)result=0;
		}
		if(!result){
			timer_irq=irq;
			clockevent_device*event=clockevent_get_current();
			if(!event||event->irq!=irq)result=irq_register(irq,late_timer_interrupt,NULL,"native-hyp-timer");
			if(result)timer_irq=IRQ_SPURIOUS;
		}
	}
	if(!result&&virtual_timer_irq==IRQ_SPURIOUS){
		unsigned irq;
		irq_type type;
		result=arm64_virtual_timer_get_irq(&irq,&type);
		if(!result){
			irq_data*data=irq_get_data(irq);
			if(!data||!(data->flags&IRQ_DATA_PER_CPU)||!data->chip||!data->chip->get_state||!data->chip->set_state)result=ENOTSUP;
			else virtual_timer_irq=irq;
		}
	}
	mutex_unlock(&timer_lock);
	return result;
}

int arm64_native_probe(unsigned*ipa_bits){
	if(!ipa_bits)return EINVAL;
	int result=native_ready();
	if(result)return result;
	return arm64_stage2_cpu_limits(ipa_bits);
}

static void release_vmid(unsigned id){
	uintn_t flags=spinlock_lock_irqsave(&vmid_lock);
	vmids[id/64]&=~(UINT64_C(1)<<(id%64));
	spinlock_unlock_irqrestore(&vmid_lock,flags);
}

int arm64_native_flush_vmid(unsigned id){
	hyp_call_data flush={.req={.id=HYP_CALL_TLBI_VMID}};
	flush.req.arg[0]=id;
	uintn_t flags=irq_save();
	int result=hyp_call(&flush)?flush.res.error:(errno?:ENOTSUP);
	irq_restore(flags);
	return result;
}

static int allocate_vmid(unsigned*id){
	uintn_t flags=spinlock_lock_irqsave(&vmid_lock);
	unsigned found;
	for(found=1;found<NATIVE_VMID_COUNT;found++)if(!(vmids[found/64]&(UINT64_C(1)<<(found%64))))break;
	if(found<NATIVE_VMID_COUNT)vmids[found/64]|=UINT64_C(1)<<(found%64);
	spinlock_unlock_irqrestore(&vmid_lock,flags);
	if(found==NATIVE_VMID_COUNT)return ENOSPC;
	/* Retire an ID's previous translations before its first new use. */
	int result=arm64_native_flush_vmid(found);
	if(result){
		release_vmid(found);
		return result;
	}
	*id=found;
	return 0;
}

arm64_native_vm*arm64_native_vm_ref(arm64_native_vm*vm){
	if(vm)__atomic_add_fetch(&vm->refs,1,__ATOMIC_RELAXED);
	return vm;
}

void arm64_native_vm_unref(arm64_native_vm*vm){
	if(!vm||__atomic_sub_fetch(&vm->refs,1,__ATOMIC_ACQ_REL))return;
	arm64_stage2_unref(vm->stage2);
	virt_memory_view_unref(vm->memory);
	release_vmid(vm->vmid);
	free(vm);
}

arm64_native_vm*arm64_native_vm_create(virt_memory_view*memory){
	if(!memory)EPRET(EINVAL);
	int result=native_ready();
	if(result)EPRET(result);
	arm64_native_vm*vm=zalloc(sizeof(*vm));
	if(!vm)return NULL;
	vm->refs=1;
	spinlock_init(&vm->lock);
	vm->memory=virt_memory_view_ref(memory);
	hyp_info info;
	vm->native_pou=!hyp_get_info(&info)&&(info.features&HYP_FEATURE_NATIVE_POU);
	if(!(vm->stage2=arm64_stage2_create(memory))){
		result=errno?:ENOMEM;
		goto fail;
	}
	if((result=allocate_vmid(&vm->vmid)))goto fail;
	return vm;
fail:
	arm64_stage2_unref(vm->stage2);
	virt_memory_view_unref(vm->memory);
	free(vm);
	EPRET(result);
}

arm64_native_vcpu*arm64_native_vcpu_ref(arm64_native_vcpu*vcpu){
	if(vcpu)__atomic_add_fetch(&vcpu->refs,1,__ATOMIC_RELAXED);
	return vcpu;
}

void arm64_native_vcpu_unref(arm64_native_vcpu*vcpu){
	if(!vcpu||__atomic_sub_fetch(&vcpu->refs,1,__ATOMIC_ACQ_REL))return;
	uintn_t flags=spinlock_lock_irqsave(&vcpu->vm->lock);
	vcpu->vm->vcpus[vcpu->id]=NULL;
	vcpu->vm->cpus[vcpu->id/64]&=~(UINT64_C(1)<<(vcpu->id%64));
	spinlock_unlock_irqrestore(&vcpu->vm->lock,flags);
	arm64_hyp_space_unref(vcpu->space);
	mm_pinned_unref(vcpu->context);
	arm64_native_vm_unref(vcpu->vm);
	free(vcpu);
}

arm64_native_vcpu*arm64_native_vcpu_create(arm64_native_vm*vm,unsigned id){
	if(!vm||id>=ARM64_NATIVE_MAX_VCPUS)EPRET(EINVAL);
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool exists=!!(vm->cpus[id/64]&(UINT64_C(1)<<(id%64)));
	if(!exists)vm->cpus[id/64]|=UINT64_C(1)<<(id%64);
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(exists)EPRET(EEXIST);
	arm64_native_vcpu*vcpu=zalloc(sizeof(*vcpu));
	if(!vcpu){
		flags=spinlock_lock_irqsave(&vm->lock);
		vm->cpus[id/64]&=~(UINT64_C(1)<<(id%64));
		spinlock_unlock_irqrestore(&vm->lock,flags);
		return NULL;
	}
	vcpu->refs=1;
	vcpu->id=id;
	vcpu->vm=arm64_native_vm_ref(vm);
	if(!(vcpu->context=mm_pinned_alloc(2))||!(vcpu->space=arm64_hyp_space_create(vcpu->context))){
		int result=errno?:ENOMEM;
		arm64_native_vcpu_unref(vcpu);
		EPRET(result);
	}
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	context->magic=NATIVE_VCPU_MAGIC;
	context->size=NATIVE_VCPU_SIZE;
	context->vmid=vm->vmid;
	context->id=id;
	context->nv.hcr=ARM64_NV_CONTEXT_HCR_RW;
	context->lower.sctlr=NATIVE_LOWER_SCTLR_RES1;
	context->lower.tcr=ARM64_STAGE1_TCR_EPD0|ARM64_STAGE1_TCR_EPD1;
	context->guest.pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	context->guest.sys[NATIVE_SCTLR]=NATIVE_INITIAL_SCTLR;
	context->guest.sys[NATIVE_CPACR]=NATIVE_INITIAL_CPACR;
	context->guest.sys[NATIVE_MPIDR]=(UINT64_C(1)<<31)|id;
	flags=spinlock_lock_irqsave(&vm->lock);
	context->root=arm64_stage2_root(vm->stage2);
	context->vtcr=arm64_stage2_control(vm->stage2);
	vm->vcpus[id]=vcpu;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	return vcpu;
}

static void retire_range(uintn_t physical,size_t size,bool instructions){
	void*data=(void*)mm_phys_to_virt(physical);
	cache_wb_inv_data(data,size);
	if(instructions)cache_inv_ins(data,size);
}

static bool large_instruction_range(virt_memory_view*memory){
	size_t executable=0;
	for(unsigned id=0;id<virt_memory_view_slot_count(memory);id++){
		virt_memory_slot slot;
		if(virt_memory_view_slot(memory,id,&slot)||!(slot.access&VIRT_MEMORY_EXECUTE))continue;
		if(slot.size>=NATIVE_ICACHE_FULL_THRESHOLD-executable)return true;
		executable+=slot.size;
	}
	return false;
}

static void retire_guest_cache(arm64_native_vm*vm,bool instructions){
	bool whole=instructions&&large_instruction_range(vm->memory);
	for(unsigned id=0;id<virt_memory_view_slot_count(vm->memory);id++){
		virt_memory_slot slot;
		if(virt_memory_view_slot(vm->memory,id,&slot))continue;
		uintn_t first=0;
		size_t length=0;
		bool code=instructions&&!whole&&(slot.access&VIRT_MEMORY_EXECUTE);
		for(size_t offset=0;offset<slot.size;offset+=PAGE_SIZE){
			uintn_t physical;
			int result=virt_memory_slot_page(&slot,offset,&physical);
			if(length&&(result||physical!=first+length)){
				retire_range(first,length,code);
				length=0;
			}
			if(result)continue;
			if(!length)first=physical;
			length+=PAGE_SIZE;
		}
		if(length)retire_range(first,length,code);
	}
	/* Every owned range has already been cleaned/invalidated to PoC. For
	 * large executable mappings, invalidate once across the shareable domain
	 * instead of repeating data-to-PoU and per-line instruction operations. */
	if(whole)__asm__ volatile("dsb ish; ic ialluis; dsb ish; isb":::"memory");
}

static bool guest_cached(const arm64_native_state*state){
	/* Without S1 the effective memory type can be noncacheable regardless
	 * of C. Preserve explicit host/guest retirement at that boundary. */
	return (state->sys[NATIVE_SCTLR]&(NATIVE_SCTLR_M|NATIVE_SCTLR_C))==(NATIVE_SCTLR_M|NATIVE_SCTLR_C);
}

static void retire_setway_once(arm64_native_vcpu*vcpu,bool instructions){
	/* Cached guests retain normal coherence. Like KVM, clean the
	 * owned view on the first set/way op and monitor cache transitions.
	 */
	if(__atomic_load_n(&vcpu->setway_flushed,__ATOMIC_RELAXED))return;
	retire_guest_cache(vcpu->vm,instructions);
	__atomic_store_n(&vcpu->setway_flushed,true,__ATOMIC_RELAXED);
#ifdef CONFIG_SELFTEST
	vcpu->test_setway_flushes++;
#endif
}

#ifdef CONFIG_SELFTEST
unsigned int arm64_native_vcpu_test_setway_flushes(const arm64_native_vcpu*vcpu){
	return vcpu->test_setway_flushes;
}
#endif

static bool retire_cache_operand(arm64_native_vm*vm,const native_vcpu_context*context,arm64_guest_cache_kind kind){
	uint64_t esr=context->esr;
	if(kind!=GUEST_CACHE_DATA_VA&&kind!=GUEST_CACHE_INSTRUCTION_VA)return false;
	unsigned reg=(esr>>5)&31;
	uint64_t address=reg==31?0:context->guest.x[reg],ipa;
	uintn_t physical;
	if(arm64_guest_virtual_ipa(&context->guest,vm->memory,address,&ipa))return false;
	if(virt_memory_translate(vm->memory,ipa,1,VIRT_MEMORY_READ,&physical))return false;
	void*data=(void*)mm_phys_to_virt(physical);
	cache_wb_inv_data(data,1);
	if(kind==GUEST_CACHE_INSTRUCTION_VA)cache_inv_ins(data,1);
	return true;
}

int arm64_native_vcpu_run(arm64_native_vcpu*vcpu,unsigned budget_us,arm64_native_exit*exit){
	return arm64_native_vcpu_run_flags(vcpu,budget_us,0,exit);
}

int arm64_native_vcpu_run_flags(arm64_native_vcpu*vcpu,unsigned budget_us,unsigned run_flags,arm64_native_exit*exit){
	if(!vcpu||!exit||!budget_us||budget_us>ARM64_NATIVE_MAX_BUDGET_US)return EINVAL;
	if(run_flags&~NRUN_ALL)return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NATIVE_POU)&&(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NATIVE_POU)&&!vcpu->vm->native_pou)return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_EL2)&&(run_flags&VIRT_RUN_UNCHANGED_TRANSLATION_WRITES))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_FAULT_TRAPS)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_AT)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_REGISTERS)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_SCTLR_WRITES)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_ZERO_VBAR)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_RESTORE_VBAR)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_CONTEXT)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_LOWER_CONTROLS)&&!(run_flags&VIRT_RUN_ARM64_NV_EL2))return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_LOWER_WRITES)&&!(run_flags&VIRT_RUN_ARM64_NV_LOWER_CONTROLS))return EINVAL;
	unsigned fault_required=VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_AT;
	if((run_flags&VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS)&&(run_flags&fault_required)!=fault_required)return EINVAL;
	if((run_flags&VIRT_RUN_ARM64_NV_EL2)&&!arm64_native_has_nv_el2())return ENOTSUP;
	if((run_flags&VIRT_RUN_ARM64_NV_FAULT_TRAPS)&&!arm64_native_has_nv_fault_traps())return ENOTSUP;
	unsigned assisted=VIRT_RUN_ARM64_NV_AT|VIRT_RUN_ARM64_NV_REGISTERS|VIRT_RUN_ARM64_NV_SCTLR_WRITES|
		VIRT_RUN_ARM64_NV_ZERO_VBAR|VIRT_RUN_ARM64_NV_RESTORE_VBAR|VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS|
		VIRT_RUN_ARM64_NV_CONTEXT|VIRT_RUN_ARM64_NV_LOWER_CONTROLS|VIRT_RUN_ARM64_NV_LOWER_WRITES;
	if(run_flags&assisted){
		hyp_info info;
		if(hyp_get_info(&info))return ENOTSUP;
		if((run_flags&VIRT_RUN_ARM64_NV_AT)&&!(info.features&HYP_FEATURE_NV_AT))return ENOTSUP;
		if((run_flags&VIRT_RUN_ARM64_NV_REGISTERS)&&!(info.features&HYP_FEATURE_NV_REGISTERS))return ENOTSUP;
		if((run_flags&VIRT_RUN_ARM64_NV_SCTLR_WRITES)&&!(info.features&HYP_FEATURE_NV_SCTLR_WRITES))return ENOTSUP;
		if((run_flags&VIRT_RUN_ARM64_NV_ZERO_VBAR)&&!(info.features&HYP_FEATURE_NV_ZERO_VBAR))return ENOTSUP;
		if((run_flags&VIRT_RUN_ARM64_NV_RESTORE_VBAR)&&!(info.features&HYP_FEATURE_NV_RESTORE_VBAR))return ENOTSUP;
		if((run_flags&VIRT_RUN_ARM64_NV_CONTEXT)&&!(info.features&HYP_FEATURE_NV_CONTEXT))return ENOTSUP;
		unsigned lower=VIRT_RUN_ARM64_NV_LOWER_CONTROLS|VIRT_RUN_ARM64_NV_LOWER_WRITES;
		if((run_flags&lower)&&!(info.features&HYP_FEATURE_NV_LOWER_CONTROLS))return ENOTSUP;
		unsigned fault_support=HYP_FEATURE_FIXUPS|HYP_FEATURE_NV_AT_TRANSLATION_FAULTS;
		if((run_flags&VIRT_RUN_ARM64_NV_AT_TRANSLATION_FAULTS)&&(info.features&fault_support)!=fault_support)return ENOTSUP;
	}
	arm64_native_vcpu_ref(vcpu);
	if(!arm64_native_claim_cpu(vcpu)){
		arm64_native_vcpu_unref(vcpu);
		return EBUSY;
	}
	int result=0;
	bool entered=false;
	uintn_t active_flags=spinlock_lock_irqsave(&vcpu->vm->lock);
	if(vcpu->vm->revoked){
		spinlock_unlock_irqrestore(&vcpu->vm->lock,active_flags);
		__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
		arm64_native_vcpu_unref(vcpu);
		return EAGAIN;
	}
	vcpu->vm->active++;
	bool entry_ready=vcpu->memory_entry_ready;
	spinlock_unlock_irqrestore(&vcpu->vm->lock,active_flags);
	memzero(exit,sizeof(*exit));
	if(__atomic_load_n(&vcpu->stopped,__ATOMIC_ACQUIRE)){
		exit->reason=NATIVE_EXIT_CANCELLED;
		goto done;
	}
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	if((run_flags&VIRT_RUN_ARM64_NV_EL2)&&(context->guest.pstate&31)==ARM64_NATIVE_PSTATE_EL0){
		result=EINVAL;
		goto done;
	}
	uint64_t frequency;
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
	if(!frequency){
		result=ENODEV;
		goto done;
	}
	context->budget=MAX((frequency*budget_us+999999)/1000000,UINT64_C(1));
	context->interrupts=__atomic_load_n(&vcpu->interrupt_lines,__ATOMIC_ACQUIRE);
	context->run_flags=run_flags;
	/* An earlier frontend proof cannot authorize a newly published memory
	 * view. Give the client one ordinary exit to recheck it after publication;
	 * active++ now prevents any further view replacement through this run. */
	if(!entry_ready)context->run_flags&=~(NRUN_NV_RESTORE_VBAR|NRUN_NV_LOWER_WRITES);
	/* Cached guest accesses use the same coherent PA as their host backing.
	 * Seed D/I coherency on the first entry and every memory-root replacement;
	 * uncached execution and trapped maintenance retain full retirement. */
	bool instructions=!!(context->guest.sys[NATIVE_SCTLR]&NATIVE_SCTLR_I);
	if(!__atomic_load_n(&vcpu->cache_ready,__ATOMIC_ACQUIRE)||!guest_cached(&context->guest))retire_guest_cache(vcpu->vm,instructions);
	__atomic_store_n(&vcpu->cache_ready,true,__ATOMIC_RELEASE);
	uintn_t flags=irq_save();
	result=arm64_stage2_check_cpu(vcpu->vm->stage2);
	bool masked=true,changed=false;
	bool host_masked=true,host_changed=false;
	clockevent_device*event=clockevent_get_current();
	uint64_t count;
	__asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(count)::"memory");
	bool guest_level=(context->guest.sys[NATIVE_CNTV_CTL]&3)==1&&
		count-context->guest.cntvoff>=context->guest.sys[NATIVE_CNTV_CVAL];
	bool physical_level=(context->guest.sys[NATIVE_CNTP_CTL]&3)==1&&
		count-context->guest.cntpoff>=context->guest.sys[NATIVE_CNTP_CVAL];
	unsigned levels=(guest_level?NATIVE_LEVEL_VIRTUAL:0)|(physical_level?NATIVE_LEVEL_PHYSICAL:0);
	if(!result&&levels!=vcpu->timer_levels){
		/* Cache preparation may cross a deadline after the VMM's sample.
		 * Give it a chance to report that transition before guest entry. */
		vcpu->timer_levels=levels;
		exit->reason=NATIVE_EXIT_INTERRUPT;
		irq_restore(flags);
		goto done;
	}
	/* Keep a pending EL2 clockevent from repeatedly exiting a masked caller. */
	if(!result&&arm64_host_is_vhe()&&event&&event->irq!=timer_irq){
		result=irq_get_irqchip_state(event->irq,IRQCHIP_STATE_MASKED,&host_masked);
		if(!result&&!host_masked){
			host_changed=true;
			result=irq_set_irqchip_state(event->irq,IRQCHIP_STATE_MASKED,true);
		}
	}
	if(!result)result=irq_get_irqchip_state(virtual_timer_irq,IRQCHIP_STATE_MASKED,&masked);
	/* A future timer may interrupt EL2 immediately when it expires. Mask
	 * an already high level, as Linux does, so the guest handler can run. */
	if(!result&&masked!=guest_level){
		changed=true;
		result=irq_set_irqchip_state(virtual_timer_irq,IRQCHIP_STATE_MASKED,guest_level);
	}
	if(!result){
		irq_enable(timer_irq);
		hyp_call_data call={.req={.id=HYP_CALL_VCPU_RUN}};
		call.req.arg[0]=mm_pinned_phys(vcpu->context);
		result=arm64_hyp_space_call(vcpu->space,&call);
		if(!result&&call.res.error)result=call.res.error;
		entered=!result;
	}
	/* The RPC has restored CNTV_CTL/CVAL and CNTVOFF before unmasking the
	 * host clockevent PPI. Never change its global descriptor enable bit. */
	if(changed){
		int restored=irq_set_irqchip_state(virtual_timer_irq,IRQCHIP_STATE_MASKED,masked);
		if(!result)result=restored;
	}
	if(host_changed){
		int restored=irq_set_irqchip_state(event->irq,IRQCHIP_STATE_MASKED,host_masked);
		if(!result)result=restored;
	}
	irq_restore(flags);
	instructions=!!(context->guest.sys[NATIVE_SCTLR]&NATIVE_SCTLR_I);
	arm64_guest_cache_kind maintenance=arm64_guest_exit_cache_kind((arm64_native_exit_reason)context->exit,context->esr);
	if(maintenance==GUEST_CACHE_INSTRUCTION_VA||maintenance==GUEST_CACHE_INSTRUCTION_ALL)instructions=true;
	if(!guest_cached(&context->guest))retire_guest_cache(vcpu->vm,instructions);
	else if(maintenance!=GUEST_CACHE_NONE){
		/* VA maintenance uses the active physical EL1 control vector under
		 * NV too. Privileged READ translation with PAN ignored is equivalent
		 * for NV1 permissions: AP[1]/XN/user separation cannot deny that read.
		 * Resolve owned backing; global or unresolved operations keep the
		 * complete retirement fallback. Named lower AT remains a client exit. */
		if(maintenance==GUEST_CACHE_DATA_ALL&&(run_flags&VIRT_RUN_ARM64_NATIVE_POU))
			retire_setway_once(vcpu,instructions);
		else if(!retire_cache_operand(vcpu->vm,context,maintenance))retire_guest_cache(vcpu->vm,instructions);
	}
	if(!result){
		exit->reason=context->exit;
		exit->esr=context->esr;
		exit->far=context->far;
		exit->hpfar=context->hpfar;
		exit->vector=context->vector;
		if(__atomic_load_n(&vcpu->stopped,__ATOMIC_ACQUIRE))exit->reason=NATIVE_EXIT_CANCELLED;
	}
done:
	active_flags=spinlock_lock_irqsave(&vcpu->vm->lock);
	if(entered&&!result&&!vcpu->vm->revoked)vcpu->memory_entry_ready=true;
	vcpu->vm->active--;
	spinlock_unlock_irqrestore(&vcpu->vm->lock,active_flags);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	arm64_native_vcpu_unref(vcpu);
	return result;
}

void arm64_native_vcpu_stop(arm64_native_vcpu*vcpu){
	if(vcpu)__atomic_store_n(&vcpu->stopped,true,__ATOMIC_RELEASE);
}

int arm64_native_vcpu_set_interrupt(arm64_native_vcpu*vcpu,virt_cpu_line line,bool asserted){
	if(!vcpu||(line!=VIRT_CPU_IRQ&&line!=VIRT_CPU_FIQ))return EINVAL;
	unsigned bit=1U<<line;
	if(asserted)__atomic_fetch_or(&vcpu->interrupt_lines,bit,__ATOMIC_RELEASE);
	else __atomic_fetch_and(&vcpu->interrupt_lines,~bit,__ATOMIC_RELEASE);
	return 0;
}

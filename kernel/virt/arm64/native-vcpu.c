/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Owned nVHE CPU execution; independent of EFI and the eventual KVM frontend. */

#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp-space.h>
#include<arch/arm64/hyp-timer.h>
#include<arch/arm64/virt-stage2.h>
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
#define NATIVE_PSTATE_ALLOWED (UINT64_C(0xf0000000)|UINT64_C(0x03f03fcf))
#define NATIVE_INITIAL_SCTLR UINT64_C(0x30d00800)
#define NATIVE_INITIAL_CPACR (UINT64_C(3)<<20)

static spinlock vmid_lock=spinlock_initiator;
static uint64_t vmids[NATIVE_VMID_COUNT/64]={1};
static mutex timer_lock=mutex_initiator("native-hyp-timer");
static unsigned timer_irq=IRQ_SPURIOUS;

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
	if(!(info.features&HYP_FEATURE_VCPU)||(info.hcr&(UINT64_C(1)<<34)))return ENOTSUP;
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
			result=irq_register(irq,late_timer_interrupt,NULL,"native-hyp-timer");
			if(result)timer_irq=IRQ_SPURIOUS;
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
	context->guest.pstate=ARM64_NATIVE_PSTATE_EL1H|0x3c0;
	context->guest.sys[NATIVE_SCTLR]=NATIVE_INITIAL_SCTLR;
	context->guest.sys[NATIVE_CPACR]=NATIVE_INITIAL_CPACR;
	flags=spinlock_lock_irqsave(&vm->lock);
	context->root=arm64_stage2_root(vm->stage2);
	context->vtcr=arm64_stage2_control(vm->stage2);
	vm->vcpus[id]=vcpu;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	return vcpu;
}

static bool take_cpu(arm64_native_vcpu*vcpu){
	unsigned expected=0;
	return __atomic_compare_exchange_n(&vcpu->busy,&expected,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED);
}

int arm64_native_vcpu_get_state(arm64_native_vcpu*vcpu,arm64_native_state*state){
	if(!vcpu||!state)return EINVAL;
	if(!take_cpu(vcpu))return EBUSY;
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	memcpy(state,&context->guest,sizeof(*state));
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return 0;
}

int arm64_native_vcpu_set_state(arm64_native_vcpu*vcpu,const arm64_native_state*state){
	if(!vcpu||!state)return EINVAL;
	unsigned mode=state->pstate&31;
	if(mode!=ARM64_NATIVE_PSTATE_EL0&&mode!=ARM64_NATIVE_PSTATE_EL1T&&mode!=ARM64_NATIVE_PSTATE_EL1H)return EINVAL;
	if((state->pstate&~NATIVE_PSTATE_ALLOWED)||(state->pc&3))return EINVAL;
	if(!take_cpu(vcpu))return EBUSY;
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	memcpy(&context->guest,state,sizeof(*state));
	__atomic_store_n(&vcpu->stopped,false,__ATOMIC_RELEASE);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	return 0;
}

static void retire_guest_cache(arm64_native_vm*vm){
	for(unsigned id=0;id<VIRT_MEMORY_SLOT_COUNT;id++){
		virt_memory_slot slot;
		if(virt_memory_view_slot(vm->memory,id,&slot))continue;
		for(size_t offset=0;offset<slot.size;offset+=PAGE_SIZE){
			uintn_t physical;
			if(virt_memory_slot_page(&slot,offset,&physical))continue;
			void*data=(void*)mm_phys_to_virt(physical);
			cache_wb_inv_data(data,PAGE_SIZE);
			if(slot.access&VIRT_MEMORY_EXECUTE)cache_inv_ins(data,PAGE_SIZE);
		}
	}
}

int arm64_native_vcpu_run(arm64_native_vcpu*vcpu,unsigned budget_us,arm64_native_exit*exit){
	if(!vcpu||!exit||!budget_us||budget_us>ARM64_NATIVE_MAX_BUDGET_US)return EINVAL;
	arm64_native_vcpu_ref(vcpu);
	if(!take_cpu(vcpu)){
		arm64_native_vcpu_unref(vcpu);
		return EBUSY;
	}
	int result=0;
	uintn_t active_flags=spinlock_lock_irqsave(&vcpu->vm->lock);
	if(vcpu->vm->revoked){
		spinlock_unlock_irqrestore(&vcpu->vm->lock,active_flags);
		__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
		arm64_native_vcpu_unref(vcpu);
		return EAGAIN;
	}
	vcpu->vm->active++;
	spinlock_unlock_irqrestore(&vcpu->vm->lock,active_flags);
	memzero(exit,sizeof(*exit));
	if(__atomic_load_n(&vcpu->stopped,__ATOMIC_ACQUIRE)){
		exit->reason=NATIVE_EXIT_CANCELLED;
		goto done;
	}
	native_vcpu_context*context=mm_pinned_data(vcpu->context);
	uint64_t frequency;
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
	if(!frequency){
		result=ENODEV;
		goto done;
	}
	context->budget=MAX((frequency*budget_us+999999)/1000000,UINT64_C(1));
	/* Until guest cache-control writes are handled, retire owned RAM on both
	 * sides of the MMU-off/cache-disabled execution boundary. */
	retire_guest_cache(vcpu->vm);
	uintn_t flags=irq_save();
	result=arm64_stage2_check_cpu(vcpu->vm->stage2);
	if(!result){
		irq_enable(timer_irq);
		hyp_call_data call={.req={.id=HYP_CALL_VCPU_RUN}};
		call.req.arg[0]=mm_pinned_phys(vcpu->context);
		result=arm64_hyp_space_call(vcpu->space,&call);
		if(!result&&call.res.error)result=call.res.error;
	}
	irq_restore(flags);
	retire_guest_cache(vcpu->vm);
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
	vcpu->vm->active--;
	spinlock_unlock_irqrestore(&vcpu->vm->lock,active_flags);
	__atomic_store_n(&vcpu->busy,0,__ATOMIC_RELEASE);
	arm64_native_vcpu_unref(vcpu);
	return result;
}

void arm64_native_vcpu_stop(arm64_native_vcpu*vcpu){
	if(vcpu)__atomic_store_n(&vcpu->stopped,true,__ATOMIC_RELEASE);
}

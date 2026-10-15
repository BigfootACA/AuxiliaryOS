/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kvm-private.h"
#include<arch/arm64/virt-fault.h>
#include<kernel/task/task-api.h>
#include<errno.h>
#include<string.h>

#define KVM_SLICE_US 10000
#define KVM_ESR_EC_SHIFT 26
#define KVM_ESR_DABT 0x24
#define KVM_ESR_IABT 0x20
#define KVM_ESR_ISV (UINT64_C(1)<<24)
#define KVM_ESR_WRITE (UINT64_C(1)<<6)
#define KVM_ESR_SIGN (UINT64_C(1)<<21)
#define KVM_ESR_WIDE (UINT64_C(1)<<15)

static uint64_t bus_value(uint64_t value,unsigned size,bool big_endian){
	if(!big_endian)return value;
	switch(size){
		case 2:return __builtin_bswap16((uint16_t)value);
		case 4:return __builtin_bswap32((uint32_t)value);
		case 8:return __builtin_bswap64(value);
		default:return value&255;
	}
}

static int complete_mmio(kvm_cpu*cpu,struct kvm_run*run){
	if(!cpu->pending.active)return 0;
	arm64_native_state state;
	int error=virt_vcpu_get_state(cpu->core,&state,sizeof(state));
	if(error)return error;
	const kvm_pending_mmio*pending=&cpu->pending;
	if(!pending->write&&pending->reg!=31){
		uint8_t bytes[8];
		memcpy(bytes,run->mmio.data,sizeof(bytes));
		uint64_t value=0;
		for(unsigned byte=0;byte<pending->size;byte++)value|=(uint64_t)bytes[byte]<<(byte*8);
		value=bus_value(value,pending->size,pending->big_endian);
		if(pending->sign_extend){
			unsigned shift=64-pending->size*8;
			value=(int64_t)(value<<shift)>>shift;
		}
		if(!pending->wide)value=(uint32_t)value;
		state.x[pending->reg]=value;
	}
	state.pc+=4;
	error=virt_vcpu_set_state(cpu->core,&state,sizeof(state));
	if(!error)cpu->pending.active=false;
	return error;
}

static void internal_exit(struct kvm_run*run,const virt_exit*exit){
	run->exit_reason=KVM_EXIT_INTERNAL_ERROR;
	memzero(&run->internal,sizeof(run->internal));
	run->internal.suberror=KVM_INTERNAL_ERROR_UNEXPECTED_EXIT_REASON;
	run->internal.ndata=4;
	run->internal.data[0]=exit->reason;
	run->internal.data[1]=exit->arm64.esr;
	unsigned ec=exit->arm64.esr>>KVM_ESR_EC_SHIFT;
	if(ec==KVM_ESR_DABT||ec==KVM_ESR_IABT){
		run->internal.data[2]=exit->arm64.far;
		run->internal.data[3]=exit->arm64.hpfar;
	}
}

/* 0 is a userspace exit; EAGAIN means a registered RAM fault was resolved. */
static int memory_exit(kvm_cpu*cpu,struct kvm_run*run,const virt_exit*exit){
	uint64_t esr=exit->arm64.esr;
	unsigned ec=esr>>KVM_ESR_EC_SHIFT;
	if(ec!=KVM_ESR_DABT&&ec!=KVM_ESR_IABT){
		internal_exit(run,exit);
		return 0;
	}
	arm64_native_state state;
	int result=virt_vcpu_get_state(cpu->core,&state,sizeof(state));
	if(result)return result;
	uint64_t address;
	virt_memory_view*memory=virt_vm_memory(cpu->owner->core);
	result=arm64_guest_fault_ipa(&state,memory,esr,exit->arm64.far,exit->arm64.hpfar,&address);
	virt_memory_view_unref(memory);
	if(result)return result;
	bool write=esr&KVM_ESR_WRITE;
	unsigned size=1U<<((esr>>22)&3);
	bool wide=!!(esr&KVM_ESR_WIDE),sign=!!(esr&KVM_ESR_SIGN);
	bool big_endian=state.sys[NATIVE_SCTLR]&(UINT64_C(1)<<((state.pstate&31)==ARM64_NATIVE_PSTATE_EL0?24:25));
	unsigned reg=(esr>>16)&31;
	if(cpu->owner->vgic&&ec==KVM_ESR_DABT&&(esr&KVM_ESR_ISV)){
		uint64_t value=bus_value(reg==31?0:state.x[reg],size,big_endian);
		int handled=arm_vgic_mmio(cpu->owner->vgic,cpu->id,address,size,&value,write);
		if(handled!=ENOENT){
			if(handled)return handled;
			if(!write&&reg!=31){
				value=bus_value(value,size,big_endian);
				unsigned shift=64-size*8;
				value=(value<<shift)>>shift;
				if(sign)value=(int64_t)(value<<shift)>>shift;
				state.x[reg]=wide?value:(uint32_t)value;
			}
			state.pc+=4;
			handled=virt_vcpu_set_state(cpu->core,&state,sizeof(state));
			return handled?:EAGAIN;
		}
	}
	virt_user_region region;
	int known=virt_user_memory_lookup(cpu->owner->source,address,&region);
	if(!known&&(!write||(region.access&VIRT_MEMORY_WRITE))){
		int result=virt_user_memory_refresh(cpu->owner->source);
		if(result)return result;
		virt_memory_view*view=virt_vm_memory(cpu->owner->core);
		uintn_t physical;
		result=virt_memory_translate(view,address,size,write?VIRT_MEMORY_WRITE:VIRT_MEMORY_READ,&physical);
		virt_memory_view_unref(view);
		return !result?EAGAIN:EFAULT;
	}
	if(known!=0&&known!=ENOENT)return known;
	if((esr>>KVM_ESR_EC_SHIFT)!=KVM_ESR_DABT||!(esr&KVM_ESR_ISV)){
		internal_exit(run,exit);
		return 0;
	}
	cpu->pending=(kvm_pending_mmio){
		.active=true,
		.write=write,
		.sign_extend=!!(esr&KVM_ESR_SIGN),
		.wide=!!(esr&KVM_ESR_WIDE),
		.size=size,
		.reg=reg,
		.big_endian=big_endian,
	};
	run->exit_reason=KVM_EXIT_MMIO;
	run->mmio.phys_addr=address;
	run->mmio.len=size;
	run->mmio.is_write=write;
	memzero(run->mmio.data,sizeof(run->mmio.data));
	uint64_t value=bus_value(reg==31?0:state.x[reg],size,big_endian);
	if(write)for(unsigned byte=0;byte<size;byte++)run->mmio.data[byte]=value>>(byte*8);
	return 0;
}

int kvm_run_cpu(kvm_cpu*cpu){
	struct kvm_run*run=mm_pinned_data(cpu->run_page);
	int error=kvm_apply_reset(cpu);
	if(error)return error;
	error=complete_mmio(cpu,run);
	if(error)return error;
	cpu->ran=true;
	for(;;){
		/* IRQs are serviced in the host between bounded native entries.
		 * Respect real scheduler demand instead of rotating on each guest
		 * timer edge or monitor budget. */
		task*current=task_current();
		if(current&&current->need_resched)task_yield();
		error=kvm_cpu_prepare(cpu,run);
		if(error){
			run->exit_reason=KVM_EXIT_INTR;
			return error;
		}
		if(virt_vm_memory_revoked(cpu->owner->core)){
			error=virt_user_memory_refresh(cpu->owner->source);
			if(error==EAGAIN){
				task_yield();
				continue;
			}
			if(error)return error;
		}
		virt_exit exit={0};
		unsigned budget=MIN(KVM_SLICE_US,cpu->owner->info.max_budget_us);
		error=virt_vcpu_run(cpu->core,budget,&exit);
		if(error==EBUSY||error==EAGAIN){
			task_yield();
			continue;
		}
		if(error)return error;
		if(!kvm_cpu_runnable(cpu))continue;
		switch(exit.reason){
			case VIRT_EXIT_HVC:
			case VIRT_EXIT_SMC:{
				bool userspace;
				error=kvm_hypercall(cpu,run,&exit,&userspace);
				if(error||userspace)return error;
				break;
			}
			case VIRT_EXIT_WFI:kvm_cpu_wait(cpu);break;
			case VIRT_EXIT_WFE:task_yield();break;
			case VIRT_EXIT_INTERRUPT:
			case VIRT_EXIT_TIMESLICE:break;
			case VIRT_EXIT_MMIO:
			case VIRT_EXIT_FAULT:
				if(exit.memory_invalidated)break;
				error=memory_exit(cpu,run,&exit);
				if(error!=EAGAIN)return error;
				break;
			case VIRT_EXIT_SYSREG:{
				uint64_t timeout;
				error=kvm_timer_poll(cpu,&timeout);
				if(error)return error;
				/* A trapped timer write has not executed yet. Report an
				 * expired old level before that write can clear it; its PC
				 * remains unchanged and the instruction safely traps again. */
				if(!cpu->owner->vgic&&cpu->timer_levels!=cpu->timer_notified){
					run->exit_reason=KVM_EXIT_INTR;
					return EINTR;
				}
				arm64_native_state state;
				error=virt_vcpu_get_state(cpu->core,&state,sizeof(state));
				if(error)return error;
				error=kvm_sysreg_exit(cpu,&state,exit.arm64.esr);
				if(error){
					internal_exit(run,&exit);
					return 0;
				}
				if((error=virt_vcpu_set_state(cpu->core,&state,sizeof(state))))return error;
				break;
			}
			default:internal_exit(run,&exit);return 0;
		}
	}
}

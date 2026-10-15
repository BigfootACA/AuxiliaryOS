/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Architected timer state and the Linux userspace-irqchip notification ABI. */

#include"kvm-private.h"
#include<errno.h>

#define TIMER_ENABLE UINT64_C(1)
#define TIMER_MASK UINT64_C(2)
#define TIMER_STATUS UINT64_C(4)
#define TIMER_SYSREG(_crm,_op2) ARM64_SYS_REG(3,3,14,_crm,_op2)

typedef enum timer_register{
	TIMER_REG_COUNTER,
	TIMER_REG_TVAL,
	TIMER_REG_CTL,
	TIMER_REG_CVAL,
}timer_register;

static uint64_t counter(void){
	uint64_t value;
	__asm__ volatile("isb; mrs %0,cntpct_el0":"=r"(value)::"memory");
	return value;
}

static void offsets(kvm_cpu*cpu,arm64_native_state*state){
	uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
	state->cntpoff=cpu->owner->timer_offsets[KVM_TIMER_PHYSICAL];
	state->cntvoff=cpu->owner->timer_offsets[KVM_TIMER_VIRTUAL];
	spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
}

bool kvm_timer_is_reg(uint64_t id){
	return id==KVM_REG_ARM_TIMER_CTL||id==KVM_REG_ARM_TIMER_CVAL||id==KVM_REG_ARM_TIMER_CNT||
		id==KVM_REG_ARM_PTIMER_CTL||id==KVM_REG_ARM_PTIMER_CVAL||id==KVM_REG_ARM_PTIMER_CNT;
}

int kvm_timer_access(kvm_cpu*cpu,arm64_native_state*state,uint64_t id,uint64_t*value,bool write,bool uapi){
	if(uapi){
		/* Linux retains swapped virtual CNT/CVAL one-reg identifiers. */
		if(id==KVM_REG_ARM_TIMER_CVAL)id=TIMER_SYSREG(3,2);
		else if(id==KVM_REG_ARM_TIMER_CNT)id=TIMER_SYSREG(0,2);
	}
	kvm_timer_kind kind;
	timer_register reg;
	switch(id){
		case TIMER_SYSREG(0,0):
			if(!write)__asm__ volatile("mrs %0,cntfrq_el0":"=r"(*value));
			return 0;
		case TIMER_SYSREG(0,1):kind=KVM_TIMER_PHYSICAL;reg=TIMER_REG_COUNTER;break;
		case TIMER_SYSREG(0,2):kind=KVM_TIMER_VIRTUAL;reg=TIMER_REG_COUNTER;break;
		case TIMER_SYSREG(2,0):kind=KVM_TIMER_PHYSICAL;reg=TIMER_REG_TVAL;break;
		case TIMER_SYSREG(2,1):kind=KVM_TIMER_PHYSICAL;reg=TIMER_REG_CTL;break;
		case TIMER_SYSREG(2,2):kind=KVM_TIMER_PHYSICAL;reg=TIMER_REG_CVAL;break;
		case TIMER_SYSREG(3,0):kind=KVM_TIMER_VIRTUAL;reg=TIMER_REG_TVAL;break;
		case TIMER_SYSREG(3,1):kind=KVM_TIMER_VIRTUAL;reg=TIMER_REG_CTL;break;
		case TIMER_SYSREG(3,2):kind=KVM_TIMER_VIRTUAL;reg=TIMER_REG_CVAL;break;
		default:return ENOENT;
	}
	offsets(cpu,state);
	uint64_t raw=counter();
	uint64_t now=raw-(kind==KVM_TIMER_VIRTUAL?state->cntvoff:state->cntpoff);
	unsigned ctl_index=kind==KVM_TIMER_VIRTUAL?NATIVE_CNTV_CTL:NATIVE_CNTP_CTL;
	unsigned cval_index=kind==KVM_TIMER_VIRTUAL?NATIVE_CNTV_CVAL:NATIVE_CNTP_CVAL;
	uint64_t*ctl=&state->sys[ctl_index],*cval=&state->sys[cval_index];
	if(write)switch(reg){
		case TIMER_REG_COUNTER:{
			if(!uapi)return ENOTSUP;
			uintn_t flags=spinlock_lock_irqsave(&cpu->owner->power_lock);
			cpu->owner->timer_offsets[kind]=raw-*value;
			for(unsigned id=0;id<ARRAY_SIZE(cpu->owner->cpus);id++){
				kvm_cpu*target=cpu->owner->cpus[id];
				if(target)wait_queue_wake_all(&target->wake);
			}
			spinlock_unlock_irqrestore(&cpu->owner->power_lock,flags);
			offsets(cpu,state);
			break;
		}
		case TIMER_REG_CTL:*ctl=*value&(TIMER_ENABLE|TIMER_MASK);break;
		case TIMER_REG_CVAL:*cval=*value;break;
		case TIMER_REG_TVAL:*cval=now+(int32_t)*value;break;
	}else switch(reg){
		case TIMER_REG_COUNTER:*value=now;break;
		case TIMER_REG_CTL:
			*value=*ctl&(TIMER_ENABLE|TIMER_MASK);
			if((*ctl&TIMER_ENABLE)&&now>=*cval)*value|=TIMER_STATUS;
			break;
		case TIMER_REG_CVAL:*value=*cval;break;
		case TIMER_REG_TVAL:*value=(uint32_t)(*cval-now);break;
	}
	return 0;
}

static int sample(kvm_cpu*cpu,uint64_t*timeout_ms,bool install){
	arm64_native_state state;
	int error=virt_vcpu_get_state(cpu->core,&state,sizeof(state));
	if(error)return error;
	uint64_t old_virtual=state.cntvoff,old_physical=state.cntpoff;
	offsets(cpu,&state);
	if(install&&(old_virtual!=state.cntvoff||old_physical!=state.cntpoff)){
		error=virt_vcpu_set_state(cpu->core,&state,sizeof(state));
		if(error)return error;
	}
	uint64_t raw=counter(),frequency;
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
	if(!frequency)return ENODEV;
	cpu->timer_levels=0;
	*timeout_ms=UINT64_MAX;
	for(kvm_timer_kind kind=KVM_TIMER_PHYSICAL;kind<KVM_TIMER_COUNT;kind++){
		bool virtual=kind==KVM_TIMER_VIRTUAL;
		uint64_t ctl=state.sys[virtual?NATIVE_CNTV_CTL:NATIVE_CNTP_CTL];
		if((ctl&(TIMER_ENABLE|TIMER_MASK))!=TIMER_ENABLE)continue;
		uint64_t now=raw-(virtual?state.cntvoff:state.cntpoff);
		uint64_t compare=state.sys[virtual?NATIVE_CNTV_CVAL:NATIVE_CNTP_CVAL];
		if(now>=compare){
			cpu->timer_levels|=virtual?KVM_ARM_DEV_EL1_VTIMER:KVM_ARM_DEV_EL1_PTIMER;
			continue;
		}
		uint64_t delta=compare-now;
		/* Saturation avoids overflow for a deliberately remote deadline.
		 * Active timers sleep to their deadline, never on a periodic poll. */
		uint64_t ms=UINT32_MAX;
		if(delta/frequency<UINT32_MAX/1000)
			ms=(delta/frequency)*1000+((delta%frequency)*1000+frequency-1)/frequency;
		*timeout_ms=MIN(*timeout_ms,MAX(ms,UINT64_C(1)));
	}
	if(cpu->owner->vgic){
		int result=arm_vgic_set_level(
			cpu->owner->vgic,cpu->id,cpu->owner->timer_irqs[KVM_TIMER_PHYSICAL],
			!!(cpu->timer_levels&KVM_ARM_DEV_EL1_PTIMER)
		);
		if(result)return result;
		result=arm_vgic_set_level(
			cpu->owner->vgic,cpu->id,cpu->owner->timer_irqs[KVM_TIMER_VIRTUAL],
			!!(cpu->timer_levels&KVM_ARM_DEV_EL1_VTIMER)
		);
		if(result)return result;
	}
	return 0;
}

int kvm_timer_poll(kvm_cpu*cpu,uint64_t*timeout_ms){
	return sample(cpu,timeout_ms,true);
}

int kvm_timer_publish(kvm_cpu*cpu){
	uint64_t timeout;
	int error=sample(cpu,&timeout,false);
	if(error)return error;
	struct kvm_run*run=mm_pinned_data(cpu->run_page);
	run->s.regs.device_irq_level=cpu->timer_levels;
	cpu->timer_notified=cpu->timer_levels;
	return 0;
}

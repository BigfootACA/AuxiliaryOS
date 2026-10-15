/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vgic-private.h"

typedef enum vgic_cpu_sysreg{
	VGIC_PMR=ARM_VGIC_SYSREG(3,0,4,6,0),
	VGIC_IAR0=ARM_VGIC_SYSREG(3,0,12,8,0),
	VGIC_EOIR0=ARM_VGIC_SYSREG(3,0,12,8,1),
	VGIC_HPPIR0=ARM_VGIC_SYSREG(3,0,12,8,2),
	VGIC_BPR0=ARM_VGIC_SYSREG(3,0,12,8,3),
	VGIC_AP0R0=ARM_VGIC_SYSREG(3,0,12,8,4),
	VGIC_AP0R3=ARM_VGIC_SYSREG(3,0,12,8,7),
	VGIC_AP1R0=ARM_VGIC_SYSREG(3,0,12,9,0),
	VGIC_AP1R3=ARM_VGIC_SYSREG(3,0,12,9,3),
	VGIC_DIR=ARM_VGIC_SYSREG(3,0,12,11,1),
	VGIC_RPR=ARM_VGIC_SYSREG(3,0,12,11,3),
	VGIC_SGI1R=ARM_VGIC_SYSREG(3,0,12,11,5),
	VGIC_ASGI1R=ARM_VGIC_SYSREG(3,0,12,11,6),
	VGIC_SGI0R=ARM_VGIC_SYSREG(3,0,12,11,7),
	VGIC_IAR1=ARM_VGIC_SYSREG(3,0,12,12,0),
	VGIC_EOIR1=ARM_VGIC_SYSREG(3,0,12,12,1),
	VGIC_HPPIR1=ARM_VGIC_SYSREG(3,0,12,12,2),
	VGIC_BPR1=ARM_VGIC_SYSREG(3,0,12,12,3),
	VGIC_CPU_CTLR=ARM_VGIC_SYSREG(3,0,12,12,4),
	VGIC_SRE=ARM_VGIC_SYSREG(3,0,12,12,5),
	VGIC_IGRPEN0=ARM_VGIC_SYSREG(3,0,12,12,6),
	VGIC_IGRPEN1=ARM_VGIC_SYSREG(3,0,12,12,7),
}vgic_cpu_sysreg;

uint8_t vgic_preemption(const vgic_cpu*cpu,uint8_t priority,unsigned group){
	unsigned bpr=cpu->bpr[group&& !cpu->common_bpr];
	return priority&~((1U<<(bpr+1))-1U);
}

uint8_t vgic_running_priority(const vgic_cpu*cpu){
	uint32_t active=cpu->apr[0]|cpu->apr[1];
	return active?(uint8_t)(__builtin_ctz(active)<<3):0xff;
}

uint32_t vgic_ack(arm_vgic*gic,vgic_cpu*cpu,unsigned group){
	unsigned intid=vgic_pick(gic,cpu,group);
	vgic_irq*irq=vgic_get_irq(gic,cpu,intid);
	if(!irq)return ARM_VGIC_SPURIOUS;
	irq->pending=false;
	irq->active_source=0;
	if(irq->sources){
		irq->active_source=(uint8_t)__builtin_ctz((unsigned)irq->sources);
		irq->sources&=~(1U<<irq->active_source);
	}
	irq->active=true;
	irq->dropped=false;
	irq->active_cpu=cpu->id;
	irq->active_group=group;
	irq->active_priority=vgic_preemption(cpu,irq->priority,group);
	cpu->apr[group]|=1U<<(irq->active_priority>>3);
	vgic_queue(gic,intid<VGIC_PRIVATE_IRQS?cpu:NULL,irq,intid);
	return intid|(gic->kind==ARM_VGIC_V2?(uint32_t)irq->active_source<<10:0);
}

void vgic_eoi(arm_vgic*gic,vgic_cpu*cpu,uint32_t token,bool deactivate_only){
	unsigned intid=token&0x3ff;
	vgic_irq*irq=vgic_get_irq(gic,cpu,intid);
	if(!irq||!irq->active||irq->active_cpu!=cpu->id)return;
	if(gic->kind==ARM_VGIC_V2&&intid<16&&irq->active_source!=((token>>10)&7))return;
	if(!deactivate_only){
		if(irq->dropped||irq->active_priority!=vgic_running_priority(cpu))return;
		cpu->apr[irq->active_group]&=~(1U<<(irq->active_priority>>3));
		irq->dropped=true;
		bool split=gic->kind==ARM_VGIC_V3?(cpu->control&2):(cpu->control&(1U<<9));
		if(split)return;
	}
	irq->active=false;
	irq->active_cpu=VGIC_NO_CPU;
	vgic_queue(gic,intid<VGIC_PRIVATE_IRQS?cpu:NULL,irq,intid);
}

void vgic_sgi(arm_vgic*gic,vgic_cpu*source,uint64_t value,unsigned group,bool legacy){
	unsigned intid=legacy?value&15:(value>>24)&15;
	unsigned filter=(value>>24)&3,targets=(value>>16)&0xff;
	uint64_t affinity=((value>>16)&0xff)<<8;
	affinity|=((value>>32)&0xff)<<16;
	affinity|=((value>>48)&0xff)<<32;
	unsigned range=(value>>44)&15;
	for(unsigned i=0;i<gic->cpu_count;i++){
		vgic_cpu*cpu=gic->order[i];
		bool selected;
		if(legacy){
			selected=filter==1?cpu!=source:filter==2?cpu==source:filter==0&&(targets&(1U<<cpu->id));
		}else if(value&(UINT64_C(1)<<40))selected=cpu!=source;
		else{
			unsigned aff0=cpu->mpidr&255;
			selected=(cpu->mpidr&(ARM_VGIC_MPIDR_MASK&~UINT64_C(0xff)))==affinity&&
				aff0/16==range&&(value&(UINT64_C(1)<<(aff0%16)));
		}
		if(!selected)continue;
		vgic_irq*irq=&cpu->local[intid];
		if(!legacy&&irq->group1!=group)continue;
		if(legacy)irq->sources|=1U<<source->id;
		else irq->pending=true;
		vgic_queue(gic,cpu,irq,intid);
	}
}

bool arm_vgic_has_sysreg(uint16_t reg,bool user){
	switch((vgic_cpu_sysreg)reg){
		case VGIC_PMR:case VGIC_BPR0:case VGIC_BPR1:case VGIC_AP0R0:case VGIC_AP1R0:
		case VGIC_CPU_CTLR:case VGIC_SRE:case VGIC_IGRPEN0:case VGIC_IGRPEN1:return true;
		case VGIC_IAR0:case VGIC_IAR1:case VGIC_EOIR0:case VGIC_EOIR1:case VGIC_HPPIR0:case VGIC_HPPIR1:
		case VGIC_DIR:case VGIC_RPR:case VGIC_SGI0R:case VGIC_SGI1R:case VGIC_ASGI1R:return !user;
		default:return !user&&((reg>VGIC_AP0R0&&reg<=VGIC_AP0R3)||(reg>VGIC_AP1R0&&reg<=VGIC_AP1R3));
	}
}

int vgic_sys_access(arm_vgic*gic,vgic_cpu*cpu,uint16_t reg,uint64_t*value,bool write,bool user){
	if(!arm_vgic_has_sysreg(reg,user))return ENXIO;
	if(user&&write&&(*value>>32))return EINVAL;
	unsigned group=reg==VGIC_BPR1||reg==VGIC_AP1R0||reg==VGIC_IGRPEN1;
	switch((vgic_cpu_sysreg)reg){
		case VGIC_PMR:
			if(write){
				if(user&&(*value&~UINT64_C(255)))return EINVAL;
				cpu->pmr=*value&VGIC_PRIORITY_MASK;
			}else *value=cpu->pmr;
			break;
		case VGIC_BPR0:case VGIC_BPR1:
			if(write){
				if(user&&(*value&~UINT64_C(7)))return EINVAL;
				cpu->bpr[group]=MAX((unsigned)*value&7,2U);
			}else *value=cpu->bpr[group];
			break;
		case VGIC_AP0R0:case VGIC_AP1R0:
			if(write)cpu->apr[group]=(uint32_t)*value;else *value=cpu->apr[group];
			break;
		case VGIC_IGRPEN0:case VGIC_IGRPEN1:
			if(write){
				if(user&&(*value&~UINT64_C(1)))return EINVAL;
				cpu->group_enabled[group]=*value&1;
			}else *value=cpu->group_enabled[group];
			break;
		case VGIC_CPU_CTLR:
			if(write){
				if(user&&(*value&~(UINT64_C(3)|VGIC_CPU_CTLR_RO)))return EINVAL;
				cpu->control=*value&3;
				cpu->common_bpr=cpu->control&1;
			}else *value=cpu->control|VGIC_CPU_CTLR_RO;
			break;
		case VGIC_SRE:
			if(!write)*value=7;
			else if(user&&(*value!=7))return EINVAL;
			break;
		case VGIC_IAR0:case VGIC_IAR1:
			if(!write)*value=vgic_ack(gic,cpu,reg==VGIC_IAR1);
			break;
		case VGIC_HPPIR0:case VGIC_HPPIR1:
			if(!write)*value=vgic_pick(gic,cpu,reg==VGIC_HPPIR1);
			break;
		case VGIC_EOIR0:case VGIC_EOIR1:
			if(write)vgic_eoi(gic,cpu,(uint32_t)*value,false);
			break;
		case VGIC_DIR:
			if(write)vgic_eoi(gic,cpu,(uint32_t)*value,true);
			break;
		case VGIC_RPR:
			if(!write)*value=vgic_running_priority(cpu);
			break;
		case VGIC_SGI0R:case VGIC_SGI1R:case VGIC_ASGI1R:
			if(write)vgic_sgi(gic,cpu,*value,reg==VGIC_SGI1R,false);
			break;
		default:if(!write)*value=0;break;
	}
	return 0;
}

int vgic_cpu_access(arm_vgic*gic,vgic_cpu*cpu,unsigned offset,uint64_t*value,bool write,bool user){
	switch((vgic_cpu_offset)offset){
		case VGIC_CPU_CONTROL:
			if(write){
				cpu->control=(uint32_t)*value&0x21f;
				cpu->group_enabled[0]=*value&1;
				cpu->group_enabled[1]=*value&2;
				cpu->common_bpr=cpu->control&(1U<<4);
			}else *value=cpu->control;
			break;
		case VGIC_CPU_PRIORITY_MASK:
			if(write)cpu->pmr=(user?*value<<3:*value)&VGIC_PRIORITY_MASK;
			else *value=user?cpu->pmr>>3:cpu->pmr;
			break;
		case VGIC_CPU_BINARY_POINT:case VGIC_CPU_ALIAS_BINARY_POINT:
			if(write)cpu->bpr[offset==VGIC_CPU_ALIAS_BINARY_POINT]=MAX((unsigned)*value&7,2U);
			else *value=cpu->bpr[offset==VGIC_CPU_ALIAS_BINARY_POINT];
			break;
		case VGIC_CPU_ACKNOWLEDGE:case VGIC_CPU_ALIAS_ACKNOWLEDGE:
			if(!write){
				unsigned first=vgic_pick(gic,cpu,0),second=vgic_pick(gic,cpu,1);
				if(offset==VGIC_CPU_ALIAS_ACKNOWLEDGE)*value=vgic_ack(gic,cpu,1);
				else if(first==ARM_VGIC_SPURIOUS&&second!=ARM_VGIC_SPURIOUS&&!(cpu->control&4))*value=1022;
				else{
					bool group1=second!=ARM_VGIC_SPURIOUS&&(first==ARM_VGIC_SPURIOUS||
						(cpu->control&4&&vgic_get_irq(gic,cpu,second)->priority<vgic_get_irq(gic,cpu,first)->priority));
					*value=vgic_ack(gic,cpu,group1);
				}
			}
			break;
		case VGIC_CPU_END_INTERRUPT:case VGIC_CPU_ALIAS_END_INTERRUPT:case VGIC_CPU_DEACTIVATE:
			if(write)vgic_eoi(gic,cpu,(uint32_t)*value,offset==VGIC_CPU_DEACTIVATE);
			break;
		case VGIC_CPU_RUNNING_PRIORITY:if(!write)*value=vgic_running_priority(cpu);break;
		case VGIC_CPU_HIGHEST_PENDING:case VGIC_CPU_ALIAS_HIGHEST_PENDING:
			if(!write)*value=vgic_pick(gic,cpu,offset==VGIC_CPU_ALIAS_HIGHEST_PENDING);
			break;
		case VGIC_CPU_ACTIVE_PRIORITIES:if(write)cpu->apr[0]=(uint32_t)*value;else *value=cpu->apr[0]|cpu->apr[1];break;
		case VGIC_CPU_IIDR:if(!write)*value=user?VGIC_CPU_IIDR_KVM_VALUE:VGIC_CPU_IIDR_VALUE;break;
		default:if(!write)*value=0;break;
	}
	return 0;
}

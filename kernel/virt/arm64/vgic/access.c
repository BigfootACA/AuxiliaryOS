/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vgic-private.h"

int arm_vgic_mmio(arm_vgic*gic,unsigned id,uint64_t address,unsigned width,uint64_t*value,bool write){
	if(!gic||!value||(width!=1&&width!=2&&width!=4&&width!=8))return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	vgic_cpu*cpu=id<ARM_VGIC_MAX_CPUS?gic->cpus[id]:NULL;
	arm_vgic_space space;
	unsigned offset;
	int result=ENOENT;
	if(!gic->initialized)goto done;
	if(vgic_decode_region(gic,address,&cpu,&space,&offset)){
		result=vgic_reg_access(gic,cpu,space,offset,width,value,write,false);
		if(!result)result=vgic_sync(gic);
	}
done:
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

int arm_vgic_register(arm_vgic*gic,unsigned id,arm_vgic_space space,unsigned offset,uint32_t*value,bool write){
	if(!gic||!value||offset%4)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	vgic_cpu*cpu=id<ARM_VGIC_MAX_CPUS?gic->cpus[id]:NULL;
	uint64_t data=*value;
	int result=vgic_reg_access(gic,cpu,space,offset,4,&data,write,true);
	if(!result){
		*value=(uint32_t)data;
		result=vgic_sync(gic);
	}
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

int arm_vgic_sysreg(arm_vgic*gic,unsigned id,uint16_t reg,uint64_t*value,bool write,bool user){
	if(!gic||!value||id>=ARM_VGIC_MAX_CPUS)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	int result=ENXIO;
	if(gic->kind!=ARM_VGIC_V3)goto done;
	if(!gic->cpus[id])result=EINVAL;
	else result=vgic_sys_access(gic,gic->cpus[id],reg,value,write,user);
	if(!result)result=vgic_sync(gic);
done:
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

int arm_vgic_line_info(arm_vgic*gic,unsigned id,unsigned intid,uint32_t*value,bool write){
	if(!gic||!value||intid%32)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	vgic_cpu*cpu=id<ARM_VGIC_MAX_CPUS?gic->cpus[id]:NULL;
	uint32_t data=0;
	for(unsigned bit=0;bit<32;bit++){
		unsigned number=intid+bit;
		vgic_irq*irq=vgic_get_irq(gic,cpu,number);
		if(!irq||number<16)continue;
		if(write){
			irq->line=!!(*value&(1U<<bit));
			vgic_queue(gic,number<VGIC_PRIVATE_IRQS?cpu:NULL,irq,number);
		}else if(irq->line)data|=1U<<bit;
	}
	int result=vgic_sync(gic);
	if(!write)*value=data;
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

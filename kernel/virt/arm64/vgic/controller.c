/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vgic-private.h"
#include<stdlib.h>

static void reset_irq(vgic_irq*irq){
	irq->target=VGIC_NO_CPU;
	irq->active_cpu=VGIC_NO_CPU;
}

arm_vgic*arm_vgic_create(arm_vgic_kind kind,unsigned ipa_bits,arm_vgic_output output,void*owner){
	if((kind!=ARM_VGIC_V2&&kind!=ARM_VGIC_V3)||ipa_bits<32||ipa_bits>48)EPRET(EINVAL);
	arm_vgic*gic=zalloc(sizeof(*gic));
	if(!gic)return NULL;
	gic->kind=kind;
	gic->limit=UINT64_C(1)<<ipa_bits;
	gic->nr_irqs=64;
	gic->dist=gic->cpu_base=gic->redist=UINT64_MAX;
	gic->output=output;
	gic->owner=owner;
	spinlock_init(&gic->lock);
	for(unsigned i=0;i<ARRAY_SIZE(gic->shared);i++)reset_irq(&gic->shared[i]);
	return gic;
}

void arm_vgic_destroy(arm_vgic*gic){
	if(!gic)return;
	for(unsigned i=0;i<gic->cpu_count;i++)free(gic->order[i]);
	while(gic->regions){
		vgic_region*region=gic->regions;
		gic->regions=region->next;
		free(region);
	}
	free(gic);
}

arm_vgic_kind arm_vgic_type(const arm_vgic*gic){
	return gic->kind;
}

bool arm_vgic_initialized(arm_vgic*gic){
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	bool initialized=gic->initialized;
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return initialized;
}

static int affinity(arm_vgic*gic,uint64_t mpidr,unsigned exclude){
	if(mpidr&~(ARM_VGIC_MPIDR_MASK|UINT64_C(0xc1000000)))return EINVAL;
	for(unsigned i=0;i<gic->cpu_count;i++){
		vgic_cpu*cpu=gic->order[i];
		if(cpu->id!=exclude&&(cpu->mpidr&ARM_VGIC_MPIDR_MASK)==(mpidr&ARM_VGIC_MPIDR_MASK))return EEXIST;
	}
	return 0;
}

int arm_vgic_attach_cpu(arm_vgic*gic,unsigned id,uint64_t mpidr){
	if(!gic||id>=ARM_VGIC_MAX_CPUS||(gic->kind==ARM_VGIC_V2&&id>=8))return EINVAL;
	vgic_cpu*cpu=zalloc(sizeof(*cpu));
	if(!cpu)return ENOMEM;
	cpu->id=id;
	cpu->mpidr=mpidr;
	cpu->asleep=gic->kind==ARM_VGIC_V3;
	cpu->bpr[0]=cpu->bpr[1]=2;
	for(unsigned i=0;i<VGIC_PRIVATE_IRQS;i++){
		reset_irq(&cpu->local[i]);
		cpu->local[i].edge=i<16;
		cpu->local[i].enabled=i<16&&gic->kind==ARM_VGIC_V2;
		cpu->local[i].target=id;
	}
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	int result=affinity(gic,mpidr,id);
	if(gic->initialized)result=EBUSY;
	else if(gic->cpus[id])result=EEXIST;
	if(!result){
		cpu->ordinal=gic->cpu_count;
		gic->cpus[id]=cpu;
		gic->order[gic->cpu_count++]=cpu;
		for(unsigned i=VGIC_PRIVATE_IRQS;i<gic->nr_irqs;i++)vgic_queue(gic,NULL,&gic->shared[i-VGIC_PRIVATE_IRQS],i);
	}
	spinlock_unlock_irqrestore(&gic->lock,flags);
	if(result)free(cpu);
	return result;
}

int arm_vgic_detach_cpu(arm_vgic*gic,unsigned id){
	if(!gic||id>=ARM_VGIC_MAX_CPUS)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	vgic_cpu*cpu=gic->cpus[id];
	int result=gic->initialized?EBUSY:0;
	if(!cpu)result=ENOENT;
	if(!result){
		for(unsigned i=cpu->ordinal;i+1<gic->cpu_count;i++){
			gic->order[i]=gic->order[i+1];
			gic->order[i]->ordinal=i;
		}
		gic->order[--gic->cpu_count]=NULL;
		gic->cpus[id]=NULL;
		for(unsigned i=VGIC_PRIVATE_IRQS;i<gic->nr_irqs;i++)vgic_queue(gic,NULL,&gic->shared[i-VGIC_PRIVATE_IRQS],i);
	}
	spinlock_unlock_irqrestore(&gic->lock,flags);
	if(!result)free(cpu);
	return result;
}

int arm_vgic_set_mpidr(arm_vgic*gic,unsigned id,uint64_t mpidr){
	if(!gic||id>=ARM_VGIC_MAX_CPUS)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	int result=gic->initialized?EBUSY:affinity(gic,mpidr,id);
	if(!gic->cpus[id])result=ENOENT;
	if(!result){
		gic->cpus[id]->mpidr=mpidr;
		for(unsigned i=VGIC_PRIVATE_IRQS;i<gic->nr_irqs;i++)vgic_queue(gic,NULL,&gic->shared[i-VGIC_PRIVATE_IRQS],i);
	}
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

int arm_vgic_find_cpu(arm_vgic*gic,uint64_t mpidr,unsigned*id){
	if(!gic||!id)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	int result=ENOENT;
	for(unsigned i=0;i<gic->cpu_count;i++)if((gic->order[i]->mpidr&ARM_VGIC_MPIDR_MASK)==(mpidr&ARM_VGIC_MPIDR_MASK)){
		*id=gic->order[i]->id;
		result=0;
		break;
	}
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

vgic_irq*vgic_get_irq(arm_vgic*gic,vgic_cpu*cpu,unsigned intid){
	if(intid>=MIN(gic->nr_irqs,1020U))return NULL;
	if(intid<VGIC_PRIVATE_IRQS)return cpu?&cpu->local[intid]:NULL;
	return &gic->shared[intid-VGIC_PRIVATE_IRQS];
}

bool vgic_pending(const vgic_irq*irq){
	return irq->pending||irq->sources||(!irq->edge&&irq->line);
}

static unsigned target(arm_vgic*gic,const vgic_irq*irq){
	if(irq->active)return irq->active_cpu;
	for(unsigned i=0;i<gic->cpu_count;i++){
		vgic_cpu*cpu=gic->order[i];
		if(gic->kind==ARM_VGIC_V2){
			if(irq->targets&(1U<<cpu->id))return cpu->id;
		}else if(irq->route&(UINT64_C(1)<<31)){
			if(!cpu->asleep)return cpu->id;
		}else if((cpu->mpidr&ARM_VGIC_MPIDR_MASK)==(irq->route&ARM_VGIC_MPIDR_MASK))return cpu->id;
	}
	return VGIC_NO_CPU;
}

void vgic_queue(arm_vgic*gic,vgic_cpu*cpu,vgic_irq*irq,unsigned intid){
	uint64_t mask=UINT64_C(1)<<(intid%64);
	if(irq->target<ARM_VGIC_MAX_CPUS&&gic->cpus[irq->target])gic->cpus[irq->target]->candidates[intid/64]&=~mask;
	irq->target=cpu?cpu->id:target(gic,irq);
	if(irq->target<ARM_VGIC_MAX_CPUS&&gic->cpus[irq->target]&&vgic_pending(irq)&&!irq->active)
		gic->cpus[irq->target]->candidates[intid/64]|=mask;
}

unsigned vgic_pick(arm_vgic*gic,vgic_cpu*cpu,unsigned group){
	if(!gic->initialized||cpu->asleep||!(gic->control&(1U<<group))||!cpu->group_enabled[group])return ARM_VGIC_SPURIOUS;
	unsigned selected=ARM_VGIC_SPURIOUS;
	uint8_t priority=0xff,running=vgic_running_priority(cpu);
	for(unsigned word=0;word<ARRAY_SIZE(cpu->candidates);word++){
		uint64_t bits=cpu->candidates[word];
		while(bits){
			unsigned bit=(unsigned)__builtin_ctzll(bits),intid=word*64+bit;
			bits&=bits-1;
			vgic_irq*irq=vgic_get_irq(gic,cpu,intid);
			if(!irq||!irq->enabled||irq->active||irq->group1!=group||irq->priority>=cpu->pmr||!vgic_pending(irq))continue;
			if(vgic_preemption(cpu,irq->priority,group)>=running)continue;
			if(irq->priority<priority){
				selected=intid;
				priority=irq->priority;
			}
		}
	}
	return selected;
}

int vgic_sync(arm_vgic*gic){
	for(unsigned i=0;i<gic->cpu_count;i++){
		vgic_cpu*cpu=gic->order[i];
		bool group0=vgic_pick(gic,cpu,0)!=ARM_VGIC_SPURIOUS,group1=vgic_pick(gic,cpu,1)!=ARM_VGIC_SPURIOUS;
		bool fiq=group0&&(gic->kind==ARM_VGIC_V3||(cpu->control&(1U<<3)));
		bool irq=group1||(group0&&!fiq);
		if(irq==cpu->irq_output&&fiq==cpu->fiq_output)continue;
		int result=0;
		if(gic->output)result=gic->output(gic->owner,cpu->id,irq,fiq);
		if(result){
			gic->error=result;
			continue;
		}
		cpu->irq_output=irq;
		cpu->fiq_output=fiq;
	}
	return gic->error;
}

int arm_vgic_set_level(arm_vgic*gic,unsigned id,unsigned intid,bool asserted){
	if(!gic||intid<16)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	vgic_cpu*cpu=id<ARM_VGIC_MAX_CPUS?gic->cpus[id]:NULL;
	vgic_irq*irq=vgic_get_irq(gic,cpu,intid);
	int result=EINVAL;
	if(irq){
		if(irq->line==asserted){
			result=gic->error;
			goto done;
		}
		if(asserted&&!irq->line&&irq->edge)irq->pending=true;
		irq->line=asserted;
		vgic_queue(gic,intid<VGIC_PRIVATE_IRQS?cpu:NULL,irq,intid);
		result=vgic_sync(gic);
	}
done:
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

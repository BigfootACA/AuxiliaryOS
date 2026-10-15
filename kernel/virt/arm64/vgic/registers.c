/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vgic-private.h"

typedef enum vgic_bank_kind{
	VGIC_BANK_GROUP,
	VGIC_BANK_ENABLE,
	VGIC_BANK_DISABLE,
	VGIC_BANK_PENDING,
	VGIC_BANK_UNPENDING,
	VGIC_BANK_ACTIVE,
	VGIC_BANK_INACTIVE,
	VGIC_BANK_PRIORITY,
	VGIC_BANK_TARGET,
	VGIC_BANK_CONFIG,
}vgic_bank_kind;

typedef struct vgic_bank{
	unsigned start;
	unsigned end;
	unsigned bits;
	vgic_bank_kind kind;
}vgic_bank;

static const vgic_bank banks[]={
	{VGIC_IGROUPR,VGIC_ISENABLER,1,VGIC_BANK_GROUP},
	{VGIC_ISENABLER,VGIC_ICENABLER,1,VGIC_BANK_ENABLE},
	{VGIC_ICENABLER,VGIC_ISPENDR,1,VGIC_BANK_DISABLE},
	{VGIC_ISPENDR,VGIC_ICPENDR,1,VGIC_BANK_PENDING},
	{VGIC_ICPENDR,VGIC_ISACTIVER,1,VGIC_BANK_UNPENDING},
	{VGIC_ISACTIVER,VGIC_ICACTIVER,1,VGIC_BANK_ACTIVE},
	{VGIC_ICACTIVER,VGIC_IPRIORITYR,1,VGIC_BANK_INACTIVE},
	{VGIC_IPRIORITYR,VGIC_ITARGETSR,8,VGIC_BANK_PRIORITY},
	{VGIC_ITARGETSR,VGIC_ICFGR,8,VGIC_BANK_TARGET},
	{VGIC_ICFGR,0xd00,2,VGIC_BANK_CONFIG},
};

static uint64_t field_read(arm_vgic*gic,vgic_cpu*cpu,vgic_irq*irq,unsigned intid,vgic_bank_kind kind,bool user){
	switch(kind){
		case VGIC_BANK_GROUP:return irq->group1;
		case VGIC_BANK_ENABLE:case VGIC_BANK_DISABLE:return irq->enabled;
		case VGIC_BANK_PENDING:
			if(user&&gic->kind==ARM_VGIC_V3)return irq->pending;
			return vgic_pending(irq);
		case VGIC_BANK_UNPENDING:
			if(user&&gic->kind==ARM_VGIC_V3)return 0;
			return vgic_pending(irq);
		case VGIC_BANK_ACTIVE:case VGIC_BANK_INACTIVE:return irq->active;
		case VGIC_BANK_PRIORITY:return irq->priority;
		case VGIC_BANK_TARGET:
			if(gic->kind==ARM_VGIC_V3)return 0;
			return intid<VGIC_PRIVATE_IRQS?1U<<cpu->id:irq->targets;
		case VGIC_BANK_CONFIG:return irq->edge?2:0;
	}
	return 0;
}

static void field_write(arm_vgic*gic,vgic_cpu*cpu,vgic_irq*irq,unsigned intid,vgic_bank_kind kind,unsigned field,bool user){
	bool v2_sgi=gic->kind==ARM_VGIC_V2&&intid<16;
	switch(kind){
		case VGIC_BANK_GROUP:
			if(!user||gic->kind==ARM_VGIC_V3||gic->iidr_ack)irq->group1=field&1;
			break;
		case VGIC_BANK_ENABLE:if(field&&!v2_sgi)irq->enabled=true;break;
		case VGIC_BANK_DISABLE:if(field&&!v2_sgi)irq->enabled=false;break;
		case VGIC_BANK_PENDING:
			if(user&&gic->kind==ARM_VGIC_V3)irq->pending=field&1;
			else if(field){
				if(v2_sgi)irq->sources|=1U<<cpu->id;
				else irq->pending=true;
			}
			break;
		case VGIC_BANK_UNPENDING:
			if(user&&gic->kind==ARM_VGIC_V3)break;
			if(field)irq->pending=false,irq->sources=0;
			break;
		case VGIC_BANK_ACTIVE:
			if(field){
				irq->active=true;
				irq->active_cpu=intid<VGIC_PRIVATE_IRQS?cpu->id:irq->target;
				irq->active_group=irq->group1;
				irq->active_priority=irq->priority;
				irq->dropped=false;
			}
			break;
		case VGIC_BANK_INACTIVE:
			if(field)irq->active=false,irq->active_cpu=VGIC_NO_CPU;
			break;
		case VGIC_BANK_PRIORITY:irq->priority=field&VGIC_PRIORITY_MASK;break;
		case VGIC_BANK_TARGET:
			if(gic->kind==ARM_VGIC_V2&&intid>=VGIC_PRIVATE_IRQS)irq->targets=field;
			break;
		case VGIC_BANK_CONFIG:if(intid>=16)irq->edge=field&2;break;
	}
	vgic_queue(gic,intid<VGIC_PRIVATE_IRQS?cpu:NULL,irq,intid);
}

static bool last_redist(arm_vgic*gic,vgic_cpu*cpu){
	if(cpu->ordinal+1==gic->cpu_count)return true;
	unsigned end=0;
	for(vgic_region*r=gic->regions;r;r=r->next){
		end+=r->count;
		if(cpu->ordinal<end)return cpu->ordinal+1==end;
	}
	return false;
}

static int redist_control(arm_vgic*gic,vgic_cpu*cpu,unsigned offset,uint64_t*value,bool write){
	if(!cpu){
		if(!write)*value=0;
		return 0;
	}
	switch(offset){
		case 0x4:if(!write)*value=VGIC_IIDR;break;
		case 0x8:case 0xc:
			if(!write){
				uint64_t aff=(cpu->mpidr&UINT64_C(0x00ffffff))|((cpu->mpidr>>8)&UINT64_C(0xff000000));
				uint64_t typer=(aff<<32)|((uint64_t)cpu->ordinal<<8)|(last_redist(gic,cpu)?16:0);
				*value=typer>>((offset-8)*8);
			}
			break;
		case VGIC_WAKER:
			if(write){
				cpu->asleep=*value&2;
				for(unsigned i=VGIC_PRIVATE_IRQS;i<gic->nr_irqs;i++)vgic_queue(gic,NULL,&gic->shared[i-VGIC_PRIVATE_IRQS],i);
			}else *value=cpu->asleep?6:0;
			break;
		case VGIC_PIDR2:if(!write)*value=3U<<4;break;
		default:if(!write)*value=0;break;
	}
	return 0;
}

int vgic_reg_access(arm_vgic*gic,vgic_cpu*cpu,arm_vgic_space space,unsigned offset,unsigned width,uint64_t*value,bool write,bool user){
	if(space==ARM_VGIC_CPU_INTERFACE){
		if(!cpu)return EINVAL;
		if(gic->kind!=ARM_VGIC_V2)return ENXIO;
		if(width!=4||offset%4){
			if(!write)*value=0;
			return 0;
		}
		return vgic_cpu_access(gic,cpu,offset,value,write,user);
	}
	bool redist=space==ARM_VGIC_REDISTRIBUTOR;
	if(redist){
		if(gic->kind!=ARM_VGIC_V3)return ENXIO;
		if(offset<VGIC_SGI_FRAME){
			if(offset==8&&width==8&&!write){
				uint64_t upper=0;
				redist_control(gic,cpu,12,&upper,false);
				redist_control(gic,cpu,8,value,false);
				*value=(uint32_t)*value|(upper<<32);
				return 0;
			}
			if(width==4&&offset%4==0)return redist_control(gic,cpu,offset,value,write);
			if(!write)*value=0;
			return 0;
		}
		offset-=VGIC_SGI_FRAME;
		if(!cpu){
			if(!write)*value=0;
			return 0;
		}
	}
	if(!redist&&offset>=VGIC_IROUTER&&offset<0x8000&&gic->kind==ARM_VGIC_V3){
		unsigned intid=(offset-VGIC_IROUTER)/8;
		vgic_irq*irq=vgic_get_irq(gic,NULL,intid);
		if(!irq||(width!=4&&width!=8)||offset%width){
			if(!write)*value=0;
			return 0;
		}
		unsigned shift=(offset%8)*8;
		uint64_t mask=width==8?UINT64_MAX:UINT32_MAX;
		if(write){
			irq->route=((irq->route&~(mask<<shift))|((*value&mask)<<shift))&(ARM_VGIC_MPIDR_MASK|(UINT64_C(1)<<31));
			vgic_queue(gic,NULL,irq,intid);
		}else *value=(irq->route>>shift)&mask;
		return 0;
	}
	for(unsigned i=0;i<ARRAY_SIZE(banks);i++){
		const vgic_bank*bank=&banks[i];
		if(offset<bank->start||offset>=bank->end)continue;
		if((bank->bits!=8&&width!=4)||width>4||offset%width){
			if(!write)*value=0;
			return 0;
		}
		unsigned start=(offset-bank->start)*8/bank->bits;
		unsigned field_mask=(1U<<bank->bits)-1;
		uint64_t read=0;
		for(unsigned field=0;field<width*8/bank->bits;field++){
			unsigned intid=start+field;
			if((redist&&intid>=VGIC_PRIVATE_IRQS)||(!redist&&gic->kind==ARM_VGIC_V3&&intid<VGIC_PRIVATE_IRQS))continue;
			vgic_irq*irq=vgic_get_irq(gic,cpu,intid);
			if(!irq)continue;
			if(write)field_write(gic,cpu,irq,intid,bank->kind,(*value>>(field*bank->bits))&field_mask,user);
			else read|=field_read(gic,cpu,irq,intid,bank->kind,user)<<(field*bank->bits);
		}
		if(!write)*value=read;
		return 0;
	}
	if(redist){
		if(!write)*value=0;
		return 0;
	}
	if(gic->kind==ARM_VGIC_V2&&offset>=VGIC_CPENDSGIR&&offset<VGIC_SPENDSGIR+16&&width<=4&&! (offset%width)){
		if(!cpu)return EINVAL;
		bool set=offset>=VGIC_SPENDSGIR;
		unsigned start=offset-(set?VGIC_SPENDSGIR:VGIC_CPENDSGIR);
		uint64_t read=0;
		for(unsigned byte=0;byte<width&&start+byte<16;byte++){
			vgic_irq*irq=&cpu->local[start+byte];
			uint8_t mask=*value>>(byte*8);
			if(write){
				if(set)irq->sources|=mask;else irq->sources&=~mask;
				vgic_queue(gic,cpu,irq,start+byte);
			}else read|=(uint64_t)irq->sources<<(byte*8);
		}
		if(!write)*value=read;
		return 0;
	}
	if(width!=4||offset%4){
		if(!write)*value=0;
		return 0;
	}
	switch((vgic_register_offset)offset){
		case VGIC_CTLR:
			if(write)gic->control=*value&3;
			else *value=gic->control|(gic->kind==ARM_VGIC_V3?VGIC_CTLR_DS|VGIC_CTLR_ARE:0);
			break;
		case VGIC_TYPER:
			if(!write){
				unsigned count=1;
				for(unsigned i=0;i<gic->cpu_count;i++)count=MAX(count,gic->order[i]->id+1);
				*value=gic->nr_irqs/32-1;
				if(gic->kind==ARM_VGIC_V2)*value|=(MIN(count,8U)-1)<<5;
				else *value|=15U<<19;
			}
			break;
		case VGIC_IIDR_REG:
			if(!write)*value=VGIC_IIDR;
			else if(user){
				if(*value!=VGIC_IIDR)return EINVAL;
				gic->iidr_ack=true;
			}
			break;
		case VGIC_SGIR:if(write&&cpu&&gic->kind==ARM_VGIC_V2)vgic_sgi(gic,cpu,*value,0,true);break;
		case VGIC_PIDR2:if(!write)*value=gic->kind==ARM_VGIC_V3?3U<<4:0;break;
		case VGIC_PIDR2_V2:if(!write)*value=gic->kind==ARM_VGIC_V2?2U<<4:0;break;
		default:if(!write)*value=0;break;
	}
	return 0;
}

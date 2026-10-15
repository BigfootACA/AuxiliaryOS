/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vgic-private.h"
#include<stdlib.h>

static bool overlap(uint64_t a,uint64_t as,uint64_t b,uint64_t bs){
	return a!=UINT64_MAX&&b!=UINT64_MAX&&as&&bs&&a<b+bs&&b<a+as;
}

bool vgic_region_overlap_locked(arm_vgic*gic,uint64_t start,uint64_t size){
	uint64_t dist_size=gic->kind==ARM_VGIC_V3?0x10000:0x1000;
	if(overlap(start,size,gic->dist,dist_size)||overlap(start,size,gic->cpu_base,0x2000))return true;
	if(overlap(start,size,gic->redist,MAX(gic->cpu_count,1U)*VGIC_REDIST_SIZE))return true;
	for(vgic_region*r=gic->regions;r;r=r->next)if(overlap(start,size,r->base,r->count*VGIC_REDIST_SIZE))return true;
	return false;
}

bool arm_vgic_overlaps(arm_vgic*gic,uint64_t start,uint64_t size){
	if(!gic||!size||start>UINT64_MAX-size)return false;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	bool result=vgic_region_overlap_locked(gic,start,size);
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

int arm_vgic_nr_irqs(arm_vgic*gic,unsigned*count,bool write){
	if(!gic||!count)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	int result=0;
	if(write){
		if(gic->initialized||gic->nr_configured)result=EBUSY;
		else if(*count<64||*count>ARM_VGIC_MAX_IRQS||*count%32)result=EINVAL;
		else gic->nr_irqs=*count,gic->nr_configured=true;
	}else *count=gic->nr_irqs;
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

int arm_vgic_region(arm_vgic*gic,arm_vgic_region_kind kind,uint64_t*value,bool write){
	if(!gic||!value)return EINVAL;
	vgic_region*candidate=NULL;
	if(write&&kind==ARM_VGIC_REDIST_REGIONS){
		candidate=zalloc(sizeof(*candidate));
		if(!candidate)return ENOMEM;
	}
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	int result=0;
	uint64_t*address=NULL,size=0,align=gic->kind==ARM_VGIC_V3?0x10000:0x1000;
	switch(kind){
		case ARM_VGIC_DIST_REGION:address=&gic->dist;size=align;break;
		case ARM_VGIC_CPU_REGION:
			if(gic->kind!=ARM_VGIC_V2)result=ENXIO;
			else address=&gic->cpu_base,size=0x2000;
			break;
		case ARM_VGIC_REDIST_REGION:
			if(gic->kind!=ARM_VGIC_V3)result=ENXIO;
			else if(gic->regions)result=EINVAL;
			else address=&gic->redist,size=MAX(gic->cpu_count,1U)*VGIC_REDIST_SIZE;
			break;
		case ARM_VGIC_REDIST_REGIONS:{
			if(gic->kind!=ARM_VGIC_V3){
				result=ENXIO;
				break;
			}
			if(gic->redist!=UINT64_MAX){
				result=EINVAL;
				break;
			}
			unsigned index=*value&0xfffU;
			vgic_region**link=&gic->regions;
			while(*link&&(*link)->index!=index)link=&(*link)->next;
			if(!write){
				if(!*link)result=ENOENT;
				else *value=((uint64_t)(*link)->count<<52)|(*link)->base|index;
				break;
			}
			uint64_t base=*value&UINT64_C(0x000fffffffff0000);
			unsigned count=*value>>52;
			if(gic->initialized)result=EBUSY;
			else if(!count||index!=gic->region_count||(*value&0xf000U))result=EINVAL;
			else if(base>=gic->limit||count*VGIC_REDIST_SIZE>gic->limit-base)result=E2BIG;
			else if(vgic_region_overlap_locked(gic,base,count*VGIC_REDIST_SIZE))result=EINVAL;
			else{
				candidate->base=base;
				candidate->count=count;
				candidate->index=index;
				*link=candidate;
				gic->region_count++;
				candidate=NULL;
			}
			break;
		}
		default:result=ENXIO;break;
	}
	if(!result&&address){
		if(!write)*value=*address;
		else if(gic->initialized)result=EBUSY;
		else if(*address!=UINT64_MAX)result=EEXIST;
		else if(*value%align)result=EINVAL;
		else if(*value>=gic->limit||size>gic->limit-*value)result=E2BIG;
		else if(vgic_region_overlap_locked(gic,*value,size))result=EINVAL;
		else *address=*value;
	}
	spinlock_unlock_irqrestore(&gic->lock,flags);
	free(candidate);
	return result;
}

int arm_vgic_initialize(arm_vgic*gic){
	if(!gic)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&gic->lock);
	int result=0;
	if(gic->initialized)goto done;
	if(!gic->cpu_count)result=ENODEV;
	else if(gic->dist==UINT64_MAX)result=ENXIO;
	else if(gic->kind==ARM_VGIC_V2&&gic->cpu_base==UINT64_MAX)result=ENXIO;
	else if(gic->kind==ARM_VGIC_V3){
		if(gic->redist!=UINT64_MAX){
			uint64_t size=gic->cpu_count*VGIC_REDIST_SIZE;
			if(size>gic->limit-gic->redist)result=E2BIG;
			else if(overlap(gic->redist,size,gic->dist,0x10000))result=EINVAL;
		}else{
			unsigned count=0;
			for(vgic_region*r=gic->regions;r;r=r->next)count+=r->count;
			if(count<gic->cpu_count)result=ENXIO;
		}
	}
	if(!result){
		gic->initialized=true;
		result=vgic_sync(gic);
	}
done:
	spinlock_unlock_irqrestore(&gic->lock,flags);
	return result;
}

bool vgic_decode_region(arm_vgic*gic,uint64_t address,vgic_cpu**cpu,arm_vgic_space*space,unsigned*offset){
	uint64_t size=gic->kind==ARM_VGIC_V3?0x10000:0x1000;
	if(gic->dist!=UINT64_MAX&&address>=gic->dist&&address-gic->dist<size){
		*space=ARM_VGIC_DISTRIBUTOR;
		*offset=address-gic->dist;
		return true;
	}
	if(gic->kind==ARM_VGIC_V2){
		if(gic->cpu_base==UINT64_MAX||address<gic->cpu_base||address-gic->cpu_base>=0x2000)return false;
		*space=ARM_VGIC_CPU_INTERFACE;
		*offset=address-gic->cpu_base;
		return true;
	}
	uint64_t relative=UINT64_MAX;
	unsigned ordinal=0;
	if(gic->redist!=UINT64_MAX&&address>=gic->redist&&address-gic->redist<gic->cpu_count*VGIC_REDIST_SIZE)
		relative=address-gic->redist;
	else for(vgic_region*r=gic->regions;r;r=r->next){
		if(address>=r->base&&address-r->base<r->count*VGIC_REDIST_SIZE){
			relative=address-r->base;
			break;
		}
		ordinal+=r->count;
	}
	if(relative==UINT64_MAX)return false;
	ordinal+=(unsigned)(relative/VGIC_REDIST_SIZE);
	*cpu=ordinal<gic->cpu_count?gic->order[ordinal]:NULL;
	*space=ARM_VGIC_REDISTRIBUTOR;
	*offset=(unsigned)(relative%VGIC_REDIST_SIZE);
	return true;
}

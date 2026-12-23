/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"arm-smmu.h"
#include<stdio.h>
#include<kernel/tty/serial.h>

/*
 * Whether the console took the line; an atomic writer refuses under
 * contention. Storm lines are written with fault_lock held, so a count
 * changes only together with the line that reports it, and a fault is
 * counted wholly before or after it.
 */
static bool smmu_fault_line(arm_smmu_hw*hw,const char*line){
	bool(*write)(const char*,size_t)=hw->fault_write?hw->fault_write:ramoops_write_atomic;
	return write(line,strlen(line));
}

/*
 * One summary period: a context that faulted since the last one reports
 * what it suppressed; one that stayed quiet ends its storm with a total
 * when anything was suppressed. A refused line keeps its count for the
 * next period. Whether a storm is still going on.
 */
static bool smmu_fault_flush_once(arm_smmu_hw*hw){
	const char*name=hw->dev?hw->dev->id:"arm-smmu";
	bool again=false;
	char line[192];
	for(unsigned c=0;c<SMMU_MAX_CONTEXTS;c++){
		uintn_t flags=spinlock_lock_irqsave(&hw->fault_lock);
		arm_smmu_fault_storms*storms=hw->fault_stopping?NULL:hw->fault_storms;
		if(!storms){
			spinlock_unlock_irqrestore(&hw->fault_lock,flags);
			return false;
		}
		arm_smmu_fault_storm*s=&storms->context[c];
		if(s->active&&!s->quiet){
			s->active=false;
		}else if(s->active){
			snprintf(line,sizeof(line),"ERROR: %s: context %u: %u more faults suppressed, last SID %#x address %#llx\n",
				name,c,s->quiet,s->last_sid,(unsigned long long)s->last_far);
			if(smmu_fault_line(hw,line)){
				s->quiet=0;
				s->active=false;
			}
		}else if(s->total>s->reported){
			snprintf(line,sizeof(line),"ERROR: %s: context %u: fault storm over, %u faults\n",name,c,s->total);
			if(smmu_fault_line(hw,line))s->total=s->reported=0;
		}else{
			s->total=s->reported=0;
		}
		again|=s->total!=0;
		spinlock_unlock_irqrestore(&hw->fault_lock,flags);
	}
	return again;
}

void smmu_fault_flush(arm_smmu_hw*hw){
	(void)smmu_fault_flush_once(hw);
}

static void smmu_fault_flush_work(work_struct*work){
	arm_smmu_fault_storms*storms=container_of(to_delayed_work(work),arm_smmu_fault_storms,flush);
	arm_smmu_hw*hw=storms->hw;
	if(smmu_fault_flush_once(hw)&&hw->fault_period_ms)
		(void)queue_delayed_work(hw->fault_queue,&storms->flush,hw->fault_period_ms);
}

/* The storm state, made on the first report; NULL when it cannot be had. */
static arm_smmu_fault_storms*smmu_fault_storms(arm_smmu_hw*hw){
	arm_smmu_fault_storms*storms=hw->fault_storms;
	if(storms)return storms;
	if(!(storms=zalloc(sizeof(*storms))))return NULL;
	storms->hw=hw;
	INIT_DELAYED_WORK(&storms->flush,smmu_fault_flush_work);
	uintn_t flags=spinlock_lock_irqsave(&hw->fault_lock);
	if(!hw->fault_storms&&!hw->fault_stopping){
		hw->fault_storms=storms;
		storms=NULL;
	}
	spinlock_unlock_irqrestore(&hw->fault_lock,flags);
	free(storms);
	return hw->fault_storms;
}

static void smmu_fault_worker(work_struct*work){
	arm_smmu_hw*hw=container_of_work(work,arm_smmu_hw,fault_work);
	arm_smmu_fault faults[ARRAY_SIZE(hw->faults)];
	bool shown[ARRAY_SIZE(hw->faults)];
	arm_smmu_fault_storms*storms=smmu_fault_storms(hw);
	const char*name=hw->dev?hw->dev->id:"arm-smmu";
	uint32_t global,syn[3];
	unsigned count,dropped;
	char line[256];
	uintn_t flags=spinlock_lock_irqsave(&hw->fault_lock);
	if(hw->fault_stopping){spinlock_unlock_irqrestore(&hw->fault_lock,flags);return;}
	count=hw->fault_count,dropped=hw->fault_dropped,global=hw->global_fault;
	memcpy(faults,hw->faults,count*sizeof(*faults));
	memcpy(syn,hw->global_syn,sizeof(syn));
	hw->fault_count=hw->fault_dropped=hw->global_fault=0;
	/*
	 * Past SMMU_FAULT_LINES in one storm a context's faults are only
	 * counted, as is one whose line the console refuses.
	 */
	for(unsigned i=0;i<count;i++){
		arm_smmu_fault_storm*s;
		shown[i]=!storms||faults[i].context>=SMMU_MAX_CONTEXTS;
		if(shown[i])continue;
		s=&storms->context[faults[i].context];
		s->total++;
		s->active=true;
		if(s->reported<SMMU_FAULT_LINES){
			snprintf(line,sizeof(line),"ERROR: %s: context %u SID %#x fault %#x syndrome %#x address %#llx terminated\n",
				name,faults[i].context,faults[i].sid,faults[i].fsr,faults[i].synr,(unsigned long long)faults[i].far);
			if(smmu_fault_line(hw,line)){
				s->reported++;
				continue;
			}
		}
		s->quiet++;
		s->last_sid=faults[i].sid;
		s->last_far=faults[i].far;
	}
	spinlock_unlock_irqrestore(&hw->fault_lock,flags);
	if(storms&&count&&hw->fault_period_ms)
		(void)queue_delayed_work(hw->fault_queue,&storms->flush,hw->fault_period_ms);
	if(global){
		snprintf(line,sizeof(line),"ERROR: %s: global fault %#x syndrome %#x/%#x/%#x\n",
			name,global,syn[0],syn[1],syn[2]);
		smmu_fault_line(hw,line);
	}
	/* without storm state every fault is shown, as before */
	for(unsigned i=0;i<count;i++){
		if(!shown[i])continue;
		snprintf(line,sizeof(line),"ERROR: %s: context %u SID %#x fault %#x syndrome %#x address %#llx terminated\n",
			name,faults[i].context,faults[i].sid,faults[i].fsr,faults[i].synr,(unsigned long long)faults[i].far);
		smmu_fault_line(hw,line);
	}
	if(dropped){
		snprintf(line,sizeof(line),"ERROR: %s: %u additional faults coalesced\n",name,dropped);
		smmu_fault_line(hw,line);
	}
	flags=spinlock_lock_irqsave(&hw->fault_lock);
	if(!hw->fault_stopping&&!hw->fault_count&&!hw->global_fault&&!hw->fault_dropped){
		for(unsigned i=0;i<hw->num_context_banks&&i<SMMU_MAX_CONTEXTS;i++)if(hw->fault_masked[i]){
			uint32_t cb=smmu_context_base(hw,i),sctlr=smmu_read(hw,cb+SMMU_CB_SCTLR);
			bool published=__atomic_load_n(&hw->context_programmed[i],__ATOMIC_ACQUIRE);
			if((published||hw->context_active[i]||hw->context_fault_owner[i]||smmu_context_irq_owned(hw,i))&&
			   (sctlr&SMMU_SCTLR_CFRE))
				smmu_write(hw,cb+SMMU_CB_SCTLR,sctlr|SMMU_SCTLR_CFIE);
			hw->fault_masked[i]=false;
		}
		if(hw->global_fault_masked){
			smmu_write(hw,SMMU_GR0_SCR0,smmu_read(hw,SMMU_GR0_SCR0)|SMMU_SCR0_GFIE);
			hw->global_fault_masked=false;
		}
		mem_barrier();
	}
	spinlock_unlock_irqrestore(&hw->fault_lock,flags);
}

void smmu_fault_init(arm_smmu_hw*hw){
	spinlock_init(&hw->fault_lock);
	INIT_WORK(&hw->fault_work,smmu_fault_worker);
	hw->fault_queue=system_highpri_wq;
	hw->fault_period_ms=1000U;
}

void smmu_fault_stop(arm_smmu_hw*hw){
	arm_smmu_fault_storms*storms;
	uintn_t flags=spinlock_lock_irqsave(&hw->fault_lock);
	hw->fault_stopping=true;
	spinlock_unlock_irqrestore(&hw->fault_lock,flags);
	(void)cancel_work_sync(&hw->fault_work);
	if(!(storms=hw->fault_storms))return;
	(void)cancel_delayed_work_sync(&storms->flush);
	/*
	 * Nothing reports faults any more: a storm still going on ends here,
	 * retried a bounded number of times while the console is contended.
	 */
	for(unsigned c=0;c<SMMU_MAX_CONTEXTS;c++){
		arm_smmu_fault_storm*s=&storms->context[c];
		char line[160];
		if(s->total<=s->reported&&!s->quiet)continue;
		snprintf(line,sizeof(line),"ERROR: %s: context %u: fault storm over at stop, %u faults\n",
			hw->dev?hw->dev->id:"arm-smmu",c,s->total);
		for(unsigned tries=0;tries<SMMU_FAULT_STOP_TRIES&&!smmu_fault_line(hw,line);tries++)
			usleep(100);
	}
	flags=spinlock_lock_irqsave(&hw->fault_lock);
	hw->fault_storms=NULL;
	spinlock_unlock_irqrestore(&hw->fault_lock,flags);
	free(storms);
}

/*
 * GFIE stays off (agents/codex/auxos-helper-smmu-gfie-rule-design.md), so a
 * global fault is read at an event of this SMMU, recorded and cleared as
 * smmu_fault_irq() does. now prints it at once together with one the worker
 * has not shown yet: after handoff stop the worker may never run.
 */
int smmu_fault_check_global(arm_smmu_hw*hw,const char*event,bool now){
	const char*name;
	uint32_t gfsr;
	uint32_t global=0;
	uint32_t syn[3];
	char line[256];
	uintn_t flags;
	if(!hw||!hw->fault_queue){
		return 0;
	}
	flags=spinlock_lock_irqsave(&hw->fault_lock);
	if(hw->fault_stopping&&!now){
		spinlock_unlock_irqrestore(&hw->fault_lock,flags);
		return 0;
	}
	gfsr=smmu_read(hw,SMMU_GR0_GFSR);
	if(gfsr){
		syn[0]=smmu_read(hw,SMMU_GR0_GFSYNR0);
		syn[1]=smmu_read(hw,SMMU_GR0_GFSYNR1);
		syn[2]=smmu_read(hw,SMMU_GR0_GFSYNR2);
		smmu_write(hw,SMMU_GR0_GFSR,gfsr);
		mem_barrier();
	}
	if(now){
		global=gfsr|hw->global_fault;
		if(!gfsr){
			memcpy(syn,hw->global_syn,sizeof(syn));
		}
		hw->global_fault=0;
	}else if(gfsr){
		if(hw->global_fault&&hw->fault_dropped<UINT_MAX){
			hw->fault_dropped++;
		}
		hw->global_fault|=gfsr;
		memcpy(hw->global_syn,syn,sizeof(syn));
		(void)queue_work(hw->fault_queue,&hw->fault_work);
	}
	spinlock_unlock_irqrestore(&hw->fault_lock,flags);
	if(gfsr){
		dev_debug(hw->dev,"global fault %#x read at %s",gfsr,event);
	}
	if(!global){
		return 0;
	}
	name=hw->dev?hw->dev->id:"arm-smmu";
	snprintf(line,sizeof(line),"ERROR: %s: global fault %#x syndrome %#x/%#x/%#x\n",
		name,global,syn[0],syn[1],syn[2]);
	for(unsigned tries=0;tries<SMMU_FAULT_STOP_TRIES&&!smmu_fault_line(hw,line);tries++){
		usleep(100);
	}
	return EIO;
}

bool smmu_fault_irq(unsigned irq,void*arg){
	arm_smmu_hw*hw=arg;
	bool handled=false;
	(void)irq;
	if(!hw||hw->num_context_banks>SMMU_MAX_CONTEXTS)return false;
	uintn_t flags=spinlock_lock_irqsave(&hw->fault_lock);
	if(hw->fault_stopping)goto out;
	uint32_t gfsr=smmu_read(hw,SMMU_GR0_GFSR);
	if(gfsr){
		uint32_t scr0=smmu_read(hw,SMMU_GR0_SCR0);
		if(scr0&SMMU_SCR0_GFIE){
			smmu_write(hw,SMMU_GR0_SCR0,scr0&~SMMU_SCR0_GFIE);
			hw->global_fault_masked=true;
		}
		if(hw->global_fault&&hw->fault_dropped<UINT_MAX)hw->fault_dropped++;
		hw->global_fault|=gfsr;
		hw->global_syn[0]=smmu_read(hw,SMMU_GR0_GFSYNR0);
		hw->global_syn[1]=smmu_read(hw,SMMU_GR0_GFSYNR1);
		hw->global_syn[2]=smmu_read(hw,SMMU_GR0_GFSYNR2);
		smmu_write(hw,SMMU_GR0_GFSR,gfsr);
		mem_barrier();
		handled=true;
	}
	for(unsigned context=0;context<hw->num_context_banks&&context<SMMU_MAX_CONTEXTS;context++){
		/*
		 * A context whose IRQ is taken faults before it is published: a
		 * reused one as soon as its live masters miss the new tables. Left
		 * unserviced, that level IRQ never drops.
		 */
		bool published=__atomic_load_n(&hw->context_programmed[context],__ATOMIC_ACQUIRE);
		if(!published&&!hw->context_active[context]&&!hw->context_fault_owner[context]&&
		   !smmu_context_irq_owned(hw,context))continue;
		uint32_t cb=smmu_context_base(hw,context);
		uint32_t fsr=smmu_fault_status(smmu_read(hw,cb+SMMU_CB_FSR));
		if(!fsr)continue;
		uint32_t sctlr=smmu_read(hw,cb+SMMU_CB_SCTLR),sid=UINT32_MAX;
		if(sctlr&SMMU_SCTLR_CFIE){
			smmu_write(hw,cb+SMMU_CB_SCTLR,sctlr&~SMMU_SCTLR_CFIE);
			hw->fault_masked[context]=true;
		}
		if(hw->profile->qcom){
			uint32_t reg=BIT(hw->pgshift)+SMMU_GR1_CBFRSYNRA(context);
			if(!smmu_check(hw,reg,sizeof(uint32_t)))sid=smmu_read(hw,reg)&UINT16_MAX;
		}
		if(hw->fault_count<ARRAY_SIZE(hw->faults)){
			arm_smmu_fault*fault=&hw->faults[hw->fault_count++];
			*fault=(arm_smmu_fault){.context=context,.fsr=fsr,.sid=sid,
				.synr=smmu_read(hw,cb+SMMU_CB_FSYNR0),.far=mmio_read64(hw->base+cb+SMMU_CB_FAR)};
		}else if(hw->fault_dropped<UINT_MAX)hw->fault_dropped++;
		(void)smmu_complete_fault(hw,context,fsr,ENOSYS);
		handled=true;
	}
	if(handled)(void)queue_work(hw->fault_queue,&hw->fault_work);
out:
	spinlock_unlock_irqrestore(&hw->fault_lock,flags);
	return handled;
}

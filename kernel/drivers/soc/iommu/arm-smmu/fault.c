/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"arm-smmu.h"
#include<stdio.h>
#include<kernel/tty/serial.h>

static void smmu_fault_worker(work_struct*work){
	arm_smmu_hw*hw=container_of_work(work,arm_smmu_hw,fault_work);
	arm_smmu_fault faults[ARRAY_SIZE(hw->faults)];
	uint32_t global,syn[3];
	unsigned count,dropped;
	char line[256];
	uintn_t flags=spinlock_lock_irqsave(&hw->fault_lock);
	if(hw->fault_stopping){spinlock_unlock_irqrestore(&hw->fault_lock,flags);return;}
	count=hw->fault_count,dropped=hw->fault_dropped,global=hw->global_fault;
	memcpy(faults,hw->faults,count*sizeof(*faults));
	memcpy(syn,hw->global_syn,sizeof(syn));
	hw->fault_count=hw->fault_dropped=hw->global_fault=0;
	spinlock_unlock_irqrestore(&hw->fault_lock,flags);
	const char*name=hw->dev?hw->dev->id:"arm-smmu";
	if(global){
		snprintf(line,sizeof(line),"ERROR: %s: global fault %#x syndrome %#x/%#x/%#x\n",
			name,global,syn[0],syn[1],syn[2]);
		(void)ramoops_write_atomic(line,strlen(line));
	}
	for(unsigned i=0;i<count;i++){
		snprintf(line,sizeof(line),"ERROR: %s: context %u SID %#x fault %#x syndrome %#x address %#llx terminated\n",
			name,faults[i].context,faults[i].sid,faults[i].fsr,faults[i].synr,(unsigned long long)faults[i].far);
		(void)ramoops_write_atomic(line,strlen(line));
	}
	if(dropped){
		snprintf(line,sizeof(line),"ERROR: %s: %u additional faults coalesced\n",name,dropped);
		(void)ramoops_write_atomic(line,strlen(line));
	}
	flags=spinlock_lock_irqsave(&hw->fault_lock);
	if(!hw->fault_stopping&&!hw->fault_count&&!hw->global_fault&&!hw->fault_dropped){
		for(unsigned i=0;i<hw->num_context_banks;i++)if(hw->fault_masked[i]){
			uint32_t cb=smmu_context_base(hw,i),sctlr=smmu_read(hw,cb+SMMU_CB_SCTLR);
			if(hw->context_active[i]&&(sctlr&SMMU_SCTLR_CFRE))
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
}

void smmu_fault_stop(arm_smmu_hw*hw){
	uintn_t flags=spinlock_lock_irqsave(&hw->fault_lock);
	hw->fault_stopping=true;
	spinlock_unlock_irqrestore(&hw->fault_lock,flags);
	(void)cancel_work_sync(&hw->fault_work);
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
	for(unsigned context=0;context<hw->num_context_banks;context++){
		if(!hw->context_active[context])continue;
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

/* Summaries of the suppressed faults; filled in by the rate limit. */
void smmu_fault_flush(arm_smmu_hw*hw){
	(void)hw;
}

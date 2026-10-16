/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"
#include"../execution-private.h"
#include<kernel/core/kexec.h>
#include<kernel/core/log.h>
#include<reference/current_el.h>
#include<reference/tcr.h>
#include<reference/id_aa64mmfr0.h>

static const char architecture_key;

static void memory_changed(efi_domain_attachment*attachment,efi_memory_change change){
	if(change==EFI_MEMORY_MAPPING_ADDED)return;
	efi_arm64_cpu_state*state=container_of(attachment,efi_arm64_cpu_state,attachment);
	if(change==EFI_MEMORY_MAPPING_UPDATED)(void)efi_arm64_native_invalidate_locked(state);
	else (void)efi_arm64_native_clear_locked(state);
}

static void release(efi_domain_attachment*attachment){
	efi_arm64_cpu_state*state=container_of(attachment,efi_arm64_cpu_state,attachment);
	(void)efi_arm64_native_clear_locked(state);
	efi_arm64_upper_release_locked(state);
	mm_unref(state->native_mm);
	state->native_mm=NULL;
	efi_arm64_table_release(state);
	free(state);
}

static efi_arm64_cpu_state*find(efi_domain*domain){
	efi_domain_attachment*attachment=efi_domain_attachment_find(domain,&architecture_key);
	return attachment?container_of(attachment,efi_arm64_cpu_state,attachment):NULL;
}

int efi_arm64_cpu_bind(efi_execution*image){
	if(!image||!image->domain)return EINVAL;
	mutex_lock_uninterruptible(&image->domain->lifecycle_lock);
	image->arm64_translation_state=find(image->domain);
	mutex_unlock(&image->domain->lifecycle_lock);
	return image->arm64_translation_state?0:ENODEV;
}

int efi_arm64_cpu_prepare(efi_domain*domain){
	if(!domain)return EINVAL;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	int error=0;
	if(find(domain))goto done;
	efi_arm64_cpu_state*state=zalloc(sizeof(*state));
	if(!state){
		error=ENOMEM;
		goto done;
	}
	state->domain=domain;
	state->attachment.key=&architecture_key;
	state->attachment.release=release;
	state->attachment.memory_changed=memory_changed;
	mutex_init(&state->lock,"efi-arm64-cpu");
	spinlock_init(&state->translation_lock);
	state->translation_idle=(wait_queue)wait_queue_initiator("efi-arm64-translation");
	arm64_stage1_init(&state->translation);
	state->native_mm=mm_new();
	if(!state->native_mm){
		free(state);
		error=ENOMEM;
		goto done;
	}
	state->native_upper=arm64_mmu_upper_create(state->native_mm->root);
	if(!state->native_upper){
		error=errno?:ENOMEM;
		mm_unref(state->native_mm);
		free(state);
		goto done;
	}
	error=efi_arm64_table_refresh(state);
	if(!error){
		/* UEFI2.11§2.3.6: one4KiB TTBR0,48-bit identity addresses, caches and
		 * stack alignment enabled. These are our firmware registers, not host CSR. */
		state->initial[ARM64_STAGE1_TTBR0]=state->root;
		tcr_data control={.value=0};
		control.r.l.T0SZ=16,control.r.l.T1SZ=16;
		control.r.l.TG0=TCR_TG0_4KB,control.r.l.TG1=TCR_TG1_4KB;
		control.r.l.EPD1=true;
		control.r.l.SH0=TCR_SH_INNER_SHARE;
		control.r.l.IRGN0=TCR_RGN_WB_WA_CACHE,control.r.l.ORGN0=TCR_RGN_WB_WA_CACHE;
		control.r.h.IPS=bit_to_tcr_ps(MIN(arm_get_phy_addr_bits(),48));
		state->initial[ARM64_STAGE1_TCR]=control.value;
		state->initial[ARM64_STAGE1_MAIR]=UINT64_C(0xff);
		state->initial[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_RES1|ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1|ARM64_STAGE1_SCTLR_M|
			ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I|ARM64_STAGE1_SCTLR_SA;
		memcpy(state->translation.registers,state->initial,sizeof(state->initial));
		efi_status status=efi_domain_attachment_install(domain,&state->attachment);
		if(status!=EFI_SUCCESS)error=status==EFI_ABORTED?ECANCELED:EIO;
	}
	if(error)release(&state->attachment);
done:
	mutex_unlock(&domain->lifecycle_lock);
	return error;
}

int efi_arm64_cpu_begin(efi_domain*domain,efi_arm64_cpu_state**state){
	if(!domain||!state)return EINVAL;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	*state=find(domain);
	if(!*state){
		mutex_unlock(&domain->lifecycle_lock);
		return ENODEV;
	}
	mutex_lock_uninterruptible(&(*state)->lock);
	int error=efi_arm64_table_refresh(*state);
	if(error){
		mutex_unlock(&(*state)->lock);
		mutex_unlock(&domain->lifecycle_lock);
		return error;
	}
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE){
		mutex_unlock(&domain->lock);
		mutex_unlock(&(*state)->lock);
		mutex_unlock(&domain->lifecycle_lock);
		return ECANCELED;
	}
	return 0;
}

void efi_arm64_cpu_end(efi_arm64_cpu_state*state){
	mutex_unlock(&state->domain->lock);
	mutex_unlock(&state->lock);
	mutex_unlock(&state->domain->lifecycle_lock);
}

void efi_arm64_cpu_run_acquire_locked(efi_arm64_cpu_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	state->translation_runs++;
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
}

void efi_arm64_cpu_run_release(efi_arm64_cpu_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	if(!--state->translation_runs)wait_queue_wake_all(&state->translation_idle);
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
}

static void drain_translation_runs(efi_arm64_cpu_state*state){
	/* cpu_begin's existing mutexes exclude new exports and other writers.
	 * A returning native run drops its lease without acquiring any of them. */
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	while(state->translation_runs){
		int error=wait_queue_wait_guarded_irqsave(&state->translation_idle,&state->translation_lock,&flags);
		if(error){
			spinlock_unlock_irqrestore(&state->translation_lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&state->translation_lock);
		}
	}
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
}

int efi_arm64_cpu_read(efi_domain*domain,arm64_stage1_register reg,uint64_t*value){
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin(domain,&state);
	if(error)return error;
	error=arm64_stage1_register_read(&state->translation,reg,value);
	efi_arm64_cpu_end(state);
	return error;
}

static bool native_regime(const efi_arm64_cpu_state*state){
	if(!(state->translation.registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M))return false;
	for(arm64_stage1_register reg=ARM64_STAGE1_SCTLR;reg<ARM64_STAGE1_PAR;reg++){
		uint64_t wanted=state->translation.registers[reg],initial=state->initial[reg];
		if(reg==ARM64_STAGE1_TTBR0||reg==ARM64_STAGE1_TTBR1){
			wanted&=ARM64_STAGE1_PA_MASK&~UINT64_C(1);
			initial&=ARM64_STAGE1_PA_MASK&~UINT64_C(1);
		}else if(reg==ARM64_STAGE1_SCTLR){
			wanted&=ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_WXN;
			initial&=ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_WXN;
		}
		if(wanted!=initial)return true;
	}
	return false;
}

int efi_arm64_cpu_write_frame(efi_domain*domain,cpu_context_aarch64*frame,arm64_stage1_register reg,uint64_t value){
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin(domain,&state);
	if(error)return error;
	drain_translation_runs(state);
	bool warn=(unsigned)reg<ARM64_STAGE1_PAR&&!state->mmu_warned;
	if(warn)state->mmu_warned=true;
	uint64_t id=domain->id;
	/* The firmware PFR0 view advertises AArch64-only EL0. These reserved
	 * fields read as one and ignore attempts to clear them before EBS too. */
	if(reg==ARM64_STAGE1_SCTLR)value|=ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1;
	arm64_stage1_state candidate=state->translation;
	if(reg>=ARM64_STAGE1_PAR)error=EINVAL;
	else error=arm64_stage1_register_write(&candidate,reg,value);
	if(!error&&(reg==ARM64_STAGE1_TTBR0||reg==ARM64_STAGE1_TTBR1)){
		uint64_t root=value&ARM64_STAGE1_PA_MASK&~UINT64_C(1);
		if(!root&&reg==ARM64_STAGE1_TTBR0)error=EFAULT;
		else if(root)error=efi_arm64_physical_ops.authorize(state,root,sizeof(uint64_t),ARM64_STAGE1_READ);
	}
	if(!error&&candidate.registers[reg]!=state->translation.registers[reg]){
		if(domain->execution!=EFI_EXECUTION_EL1)error=efi_arm64_native_seed_locked(state,frame);
		if(!error){
			uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
			state->translation=candidate;
			state->native_active=native_regime(state);
			spinlock_unlock_irqrestore(&state->translation_lock,flags);
		}
	}
	/* The shared model drives EL0 shadows or the isolated EL1 bank; only
	 * successful EBS may install it as physical host translation state. */
	if(!error)state->mmu_pending=true;
	efi_arm64_cpu_end(state);
	if(warn){
		if(domain->execution==EFI_EXECUTION_EL1)
			log_warn("EFI Runtime %llu: guest MMU configuration remains isolated until physical handoff",id);
		else log_warn(
			"EFI Runtime %llu: MMU configuration before ExitBootServices is emulated; hardware activation is deferred until handoff",id
		);
	}
	return error;
}

int efi_arm64_cpu_write(efi_domain*domain,arm64_stage1_register reg,uint64_t value){
	return efi_arm64_cpu_write_frame(domain,NULL,reg,value);
}

int efi_arm64_cpu_translate(
	efi_domain*domain,uint64_t address,arm64_stage1_access access,
	arm64_stage1_level level,uint64_t*par
){
	if(!par)return EINVAL;
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin(domain,&state);
	if(error)return error;
	arm64_stage1_state translated=state->translation;
	arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
	operations.read_authorized=efi_arm64_table_read_locked;
	error=arm64_stage1_address_translate(&translated,&operations,state,address,access,level);
	if(!error){
		*par=translated.registers[ARM64_STAGE1_PAR];
		uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
		state->translation.registers[ARM64_STAGE1_PAR]=*par;
		spinlock_unlock_irqrestore(&state->translation_lock,flags);
	}
	efi_arm64_cpu_end(state);
	return error;
}

int efi_arm64_cpu_invalidate(efi_domain*domain){
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin(domain,&state);
	if(error)return error;
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	arm64_stage1_invalidate(&state->translation);
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	error=efi_arm64_native_invalidate_locked(state);
	efi_arm64_cpu_end(state);
	return error;
}

int efi_arm64_cpu_hold(efi_domain*domain,kexec_plan*plan){
	if(!domain||!plan)return EINVAL;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_arm64_cpu_state*state=find(domain);
	int error=ENODEV;
	if(!state)goto done;
	mutex_lock_uninterruptible(&state->lock);
	if(state->sealed){
		error=EBUSY;
		goto unlock;
	}
	/* Exit callbacks may still create identity mappings. Preserve a spare
	 * table chunk before the plan becomes immutable, without late allocation. */
	error=efi_arm64_table_refresh(state);
	unsigned spare=0;
	for(list*l=list_first(state->chunks);l;l=list_next(l)){
		container_val(chunk,l,efi_arm64_table_chunk,node);
		spare+=EFI_ARM64_TABLE_CHUNK_PAGES-chunk->used;
	}
	if(!error&&spare<EFI_ARM64_TABLE_CHUNK_PAGES/2){
		error=efi_arm64_table_grow(state);
		if(!error)error=efi_arm64_table_refresh(state);
	}
	if(error)goto unlock;
	for(list*l=list_first(state->chunks);!error&&l;l=list_next(l)){
		container_val(chunk,l,efi_arm64_table_chunk,node);
		error=kexec_plan_preserve(plan,chunk->region->memory,0,mm_pinned_size(chunk->region->memory),KEXEC_MEMORY_READ);
	}
	if(!error)state->sealed=true;
unlock:
	mutex_unlock(&state->lock);
done:
	mutex_unlock(&domain->lifecycle_lock);
	return error;
}

void efi_arm64_cpu_unseal(efi_domain*domain){
	if(!domain)return;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_arm64_cpu_state*state=find(domain);
	if(state){
		mutex_lock_uninterruptible(&state->lock);
		state->sealed=false;
		mutex_unlock(&state->lock);
	}
	mutex_unlock(&domain->lifecycle_lock);
}

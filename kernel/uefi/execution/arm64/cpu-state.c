/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"
#include"../execution-private.h"
#include<kernel/core/kexec.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/tlb.h>
#include<kernel/virt/engine.h>
#include<reference/current_el.h>
#include<reference/tcr.h>
#include<reference/id_aa64mmfr0.h>

static const char architecture_keys[ARM64_STAGE1_EL2+1];

static void memory_changed(efi_domain_attachment*attachment,efi_memory_change change){
	if(change==EFI_MEMORY_MAPPING_ADDED)return;
	efi_arm64_cpu_state*state=container_of(attachment,efi_arm64_cpu_state,attachment);
	if(change==EFI_MEMORY_MAPPING_UPDATED)(void)efi_arm64_native_invalidate_locked(state);
	else (void)efi_arm64_native_clear_locked(state);
}

static void memory_reused(efi_domain_attachment*attachment,uintn_t physical,size_t pages){
	efi_arm64_patch_reused_locked(container_of(attachment,efi_arm64_cpu_state,attachment),physical,pages);
}

static void release(efi_domain_attachment*attachment){
	efi_arm64_cpu_state*state=container_of(attachment,efi_arm64_cpu_state,attachment);
	(void)efi_arm64_native_clear_locked(state);
	efi_arm64_upper_release_locked(state);
	mm_unref(state->native_mm);
	state->native_mm=NULL;
	efi_arm64_patch_release_locked(state);
	efi_arm64_serial_release_locked(state);
	efi_arm64_table_release(state);
	free(state);
}

efi_arm64_cpu_state*efi_arm64_cpu_find_level(efi_domain*domain,arm64_stage1_level level){
	if(level!=ARM64_STAGE1_EL1&&level!=ARM64_STAGE1_EL2)return NULL;
	efi_domain_attachment*attachment=efi_domain_attachment_find(domain,architecture_keys+level);
	return attachment?container_of(attachment,efi_arm64_cpu_state,attachment):NULL;
}

arm64_stage1_level efi_arm64_cpu_current_level(const efi_execution*image){
	if(image&&image->arm64_cpu.level==ARM64_EMULATED_LEVEL_EL2)return ARM64_STAGE1_EL2;
	return ARM64_STAGE1_EL1;
}

efi_arm64_cpu_state*efi_arm64_cpu_image_state(efi_execution*image){
	if(!image||!image->domain)return NULL;
	efi_arm64_cpu_state*state=image->arm64_translation_state;
	if(efi_arm64_cpu_current_level(image)==ARM64_STAGE1_EL2)state=image->arm64_el2_translation_state;
	if(!state||state->domain!=image->domain||efi_arm64_translation_level(state)!=efi_arm64_cpu_current_level(image))return NULL;
	return state;
}

int efi_arm64_cpu_thread_init(efi_execution*image){
	if(!image||!image->arm64_translation_state)return EINVAL;
	arm64_emulated_level level=ARM64_EMULATED_LEVEL_EL1;
	if(image->arm64_el2_translation_state)level=ARM64_EMULATED_LEVEL_EL2;
	return arm64_emulated_cpu_init_level(&image->arm64_cpu,level);
}

static void drain_translation_runs(efi_arm64_cpu_state*state);

/* Firmware's identity translation reaches the 48-bit IPS range TCR names. */
static uint64_t identity_limit(void){
	return UINT64_C(1)<<MIN(arm_get_phy_addr_bits(),48);
}

/* A window may cover MMIO or holes in the physical map, never RAM, the
 * kernel, firmware or reserved memory: Device mappings override RAM VMAs. */
bool efi_arm64_device_window_valid(const efi_arm64_device_window*window,uint64_t*generation){
	return mm_phy_range_mmio(window->base,window->size,generation);
}

static int device_range(uint64_t base,uint64_t size,efi_arm64_device_window*window){
	uint64_t offset=base&(PAGE_SIZE-1),limit=identity_limit();
	if(!size||base>=limit||size>limit-base)return EINVAL;
	window->base=base-offset;
	window->size=round_up(size+offset,PAGE_SIZE);
	if(window->size>limit-window->base)return EINVAL;
	return 0;
}

/* Caller holds state->lock, which keeps new runs from taking a lease, and
 * has drained the running ones: no CPU walks these tables meanwhile, and a
 * native run invalidates its TLB as it enters. The rebuild ignores the
 * memory generation. */
static int device_refresh(efi_domain*domain,efi_arm64_cpu_state*state){
	state->mapping_generation=~__atomic_load_n(&domain->memory_generation,__ATOMIC_ACQUIRE);
	int error=efi_arm64_table_refresh(state);
	if(error)return error;
	/* Nothing may keep the old leaves: neither the native mapping cache
	 * nor any CPU's TLB, whichever runs this Runtime next. */
	error=efi_arm64_native_invalidate_locked(state);
	arch_flush_tlb_all();
	return error;
}

static bool same_window(const efi_arm64_device_window*a,const efi_arm64_device_window*b){
	return a->base==b->base&&a->size==b->size;
}

/* A refresh may drop and reorder windows; undo by value, never by slot. */
static void forget_window(efi_arm64_cpu_state*state,const efi_arm64_device_window*window){
	for(unsigned i=0;i<state->device_window_count;i++)if(same_window(&state->device_windows[i],window)){
		state->device_windows[i]=state->device_windows[--state->device_window_count];
		return;
	}
}

static void restore_window(efi_arm64_cpu_state*state,const efi_arm64_device_window*window){
	for(unsigned i=0;i<state->device_window_count;i++)if(same_window(&state->device_windows[i],window))return;
	if(state->device_window_count<EFI_ARM64_DEVICE_WINDOWS&&efi_arm64_device_window_valid(window,NULL))
		state->device_windows[state->device_window_count++]=*window;
}

int efi_arm64_cpu_map_device_locked(efi_domain*domain,uint64_t base,uint64_t size){
	efi_arm64_device_window window;
	int error=device_range(base,size,&window);
	if(error)return error;
	if(!efi_arm64_device_window_valid(&window,NULL))return EPERM;
	efi_arm64_cpu_state*state=efi_arm64_cpu_find_level(domain,ARM64_STAGE1_EL1);
	if(!state)return ENODEV;
	mutex_lock_uninterruptible(&state->lock);
	drain_translation_runs(state);
	for(unsigned i=0;i<state->device_window_count;i++){
		const efi_arm64_device_window*other=&state->device_windows[i];
		if(other->base==window.base&&other->size==window.size)goto done;
		if(window.base<other->base+other->size&&other->base<window.base+window.size){
			error=EBUSY;
			goto done;
		}
	}
	if(state->device_window_count>=EFI_ARM64_DEVICE_WINDOWS){
		error=ENOSPC;
		goto done;
	}
	state->device_windows[state->device_window_count++]=window;
	if((error=device_refresh(domain,state)))forget_window(state,&window);
done:
	mutex_unlock(&state->lock);
	return error;
}

int efi_arm64_cpu_unmap_device_locked(efi_domain*domain,uint64_t base,uint64_t size){
	efi_arm64_device_window window;
	int error=device_range(base,size,&window);
	if(error)return error;
	efi_arm64_cpu_state*state=efi_arm64_cpu_find_level(domain,ARM64_STAGE1_EL1);
	if(!state)return ENODEV;
	mutex_lock_uninterruptible(&state->lock);
	drain_translation_runs(state);
	error=ENOENT;
	for(unsigned i=0;i<state->device_window_count;i++){
		if(state->device_windows[i].base!=window.base||state->device_windows[i].size!=window.size)continue;
		state->device_windows[i]=state->device_windows[--state->device_window_count];
		/* A failed rebuild keeps the window, as a failed map drops it. */
		if((error=device_refresh(domain,state)))restore_window(state,&window);
		break;
	}
	mutex_unlock(&state->lock);
	return error;
}

/*
 * The yielded debug controller's registers, with the lifecycle lock held:
 * each must lie in the DBG2 aperture the image is given and pass normal MMIO
 * validation.
 */
int efi_domain_map_debug_windows_locked(efi_domain*domain){
	for(unsigned i=0;i<domain->debug_mmio_count;i++){
		const device_debug_mmio*window=&domain->debug_mmio[i];
		int error=efi_configuration_debug_port(domain,window->base,window->size);
		if(!error)error=efi_arm64_cpu_map_device_locked(domain,window->base,window->size);
		if(error){
			log_error("boot debugger window %#llx+%#llx not mapped: %s",
				(unsigned long long)window->base,(unsigned long long)window->size,strerror(error));
			return error;
		}
	}
	return 0;
}

int efi_domain_map_device(efi_domain*domain,uint64_t base,uint64_t size){
	if(!domain)return EINVAL;
	/* Only registers of a debug port this Runtime's own DBG2 hands it. */
	int entitled=efi_configuration_debug_port(domain,base,size);
	if(entitled)return entitled;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	int error=efi_arm64_cpu_map_device_locked(domain,base,size);
	mutex_unlock(&domain->lifecycle_lock);
	return error;
}

int efi_domain_unmap_device(efi_domain*domain,uint64_t base,uint64_t size){
	if(!domain)return EINVAL;
	/* Only what efi_domain_map_device() may map, never the lent console. */
	int entitled=efi_configuration_debug_port(domain,base,size);
	if(entitled)return entitled;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	int error=efi_arm64_cpu_unmap_device_locked(domain,base,size);
	mutex_unlock(&domain->lifecycle_lock);
	return error;
}

int efi_domain_sync_translation(efi_domain*domain){
	if(!domain)return EINVAL;
	for(arm64_stage1_level level=ARM64_STAGE1_EL1;level<=ARM64_STAGE1_EL2;level++){
		mutex_lock_uninterruptible(&domain->lifecycle_lock);
		bool present=efi_arm64_cpu_find_level(domain,level)!=NULL;
		mutex_unlock(&domain->lifecycle_lock);
		if(!present)continue;
		/* Beginning a run rebuilds whatever changed, with break-before-make,
		 * the TLB invalidation and the guest VM held out meanwhile. */
		efi_arm64_cpu_state*state;
		int error=efi_arm64_cpu_begin_level(domain,level,&state);
		if(error)return error;
		efi_arm64_cpu_end(state);
	}
	return 0;
}

int efi_arm64_cpu_bind(efi_execution*image){
	if(!image||!image->domain)return EINVAL;
	mutex_lock_uninterruptible(&image->domain->lifecycle_lock);
	image->arm64_translation_state=efi_arm64_cpu_find_level(image->domain,ARM64_STAGE1_EL1);
	image->arm64_el2_translation_state=efi_arm64_cpu_find_level(image->domain,ARM64_STAGE1_EL2);
	mutex_unlock(&image->domain->lifecycle_lock);
	return image->arm64_translation_state?0:ENODEV;
}

static int prepare_level(efi_domain*domain,arm64_stage1_level level){
	int error=0;
	if(efi_arm64_cpu_find_level(domain,level))return 0;
	efi_arm64_cpu_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	state->warning_owner=level==ARM64_STAGE1_EL1?state:efi_arm64_cpu_find_level(domain,ARM64_STAGE1_EL1);
	state->attachment.key=architecture_keys+level;
	state->attachment.release=release;
	state->attachment.memory_changed=memory_changed;
	state->attachment.memory_reused=memory_reused;
	mutex_init(&state->lock,"efi-arm64-cpu");
	spinlock_init(&state->translation_lock);
	state->translation_idle=(wait_queue)wait_queue_initiator("efi-arm64-translation");
	arm64_stage1_init(&state->translation);
	if(level==ARM64_STAGE1_EL2)state->translation.regime=ARM64_STAGE1_REGIME_EL2;
	state->native_mm=mm_new();
	if(!state->native_mm){
		free(state);
		return ENOMEM;
	}
	state->native_upper=arm64_mmu_upper_create(state->native_mm->root);
	if(!state->native_upper){
		error=errno?:ENOMEM;
		mm_unref(state->native_mm);
		free(state);
		return error;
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
		state->initial[ARM64_STAGE1_MAIR]=EFI_ARM64_FIRMWARE_MAIR;
		state->initial[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_RES1|ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1|ARM64_STAGE1_SCTLR_M|
			ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I|ARM64_STAGE1_SCTLR_SA;
		if(level==ARM64_STAGE1_EL2){
			uint64_t ps=bit_to_tcr_ps(MIN(arm_get_phy_addr_bits(),48));
			state->initial[ARM64_STAGE1_TCR]=ARM64_STAGE1_TCR_EL2_RES1|16|(ps<<ARM64_STAGE1_TCR_EL2_PS_SHIFT)|(control.value&UINT64_C(0xff00));
			state->initial[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_EL2_RES1|ARM64_STAGE1_SCTLR_M|
				ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I|ARM64_STAGE1_SCTLR_SA;
		}
		memcpy(state->translation.registers,state->initial,sizeof(state->initial));
		efi_status status=efi_domain_attachment_install(domain,&state->attachment);
		if(status!=EFI_SUCCESS)error=status==EFI_ABORTED?ECANCELED:EIO;
	}
	if(error)release(&state->attachment);
	return error;
}

int efi_arm64_cpu_prepare(efi_domain*domain){
	if(!domain)return EINVAL;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	int error=prepare_level(domain,ARM64_STAGE1_EL1);
	kexec_execution_level physical=KEXEC_LEVEL_EL1;
	bool upper=domain->execution==EFI_EXECUTION_EL0;
	if(domain->execution==EFI_EXECUTION_EL1){
		virt_engine_info info;
		unsigned required=VIRT_ENGINE_ARM64_NV_EL2|VIRT_ENGINE_ARM64_NV_TRANSLATION_READS;
		upper=!virt_engine_query(domain->engine,&info)&&(info.features&required)==required;
	}
	if(!error&&upper&&domain->handoff!=EFI_HANDOFF_VM&&!kexec_arm64_preferred_level(&physical)&&physical==KEXEC_LEVEL_EL2)
		error=prepare_level(domain,ARM64_STAGE1_EL2);
	mutex_unlock(&domain->lifecycle_lock);
	return error;
}

int efi_arm64_cpu_begin(efi_domain*domain,efi_arm64_cpu_state**state){
	return efi_arm64_cpu_begin_level(domain,ARM64_STAGE1_EL1,state);
}

int efi_arm64_cpu_begin_level(efi_domain*domain,arm64_stage1_level level,efi_arm64_cpu_state**state){
	if(!domain||!state)return EINVAL;
	if(level!=ARM64_STAGE1_EL1&&level!=ARM64_STAGE1_EL2)return EINVAL;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	*state=efi_arm64_cpu_find_level(domain,level);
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
	return efi_arm64_cpu_read_level(domain,ARM64_STAGE1_EL1,reg,value);
}

int efi_arm64_cpu_read_level(efi_domain*domain,arm64_stage1_level level,arm64_stage1_register reg,uint64_t*value){
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(domain,level,&state);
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
	return efi_arm64_cpu_write_level_frame(domain,ARM64_STAGE1_EL1,frame,reg,value);
}

int efi_arm64_cpu_write_level_frame(
	efi_domain*domain,arm64_stage1_level level,cpu_context_aarch64*frame,
	arm64_stage1_register reg,uint64_t value
){
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(domain,level,&state);
	if(error)return error;
	drain_translation_runs(state);
	bool warn=(unsigned)reg<ARM64_STAGE1_PAR&&!state->warning_owner->mmu_warned;
	if(warn)state->warning_owner->mmu_warned=true;
	uint64_t id=domain->id;
	bool mmu_was_enabled=!!(
		state->translation.registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M
	);
	/* The firmware PFR0 view advertises AArch64-only EL0. These reserved
	 * fields read as one and ignore attempts to clear them before EBS too. */
	if(reg==ARM64_STAGE1_SCTLR&&level==ARM64_STAGE1_EL1)value|=ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1;
	if(reg==ARM64_STAGE1_SCTLR&&level==ARM64_STAGE1_EL2)value|=ARM64_STAGE1_SCTLR_EL2_RES1;
	arm64_stage1_state candidate=state->translation;
	if(reg>=ARM64_STAGE1_PAR)error=EINVAL;
	else error=arm64_stage1_register_write(&candidate,reg,value);
	if(!error&&(reg==ARM64_STAGE1_TTBR0||reg==ARM64_STAGE1_TTBR1)){
		uint64_t root=value&ARM64_STAGE1_PA_MASK&~UINT64_C(1);
		if(!root&&reg==ARM64_STAGE1_TTBR0&&(candidate.registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M))error=EFAULT;
		else if(root)error=efi_arm64_physical_ops.authorize(state,root,sizeof(uint64_t),ARM64_STAGE1_READ);
	}
	if(!error&&candidate.registers[reg]!=state->translation.registers[reg]){
		if(!efi_execution_el1(domain->execution))error=efi_arm64_native_seed_locked(state,frame);
		if(!error){
			uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
			state->translation=candidate;
			state->native_active=native_regime(state);
			spinlock_unlock_irqrestore(&state->translation_lock,flags);
			/* Physical stores bypass shadows, so none may survive a regime change. */
			if(mmu_was_enabled!=!!(
				candidate.registers[ARM64_STAGE1_SCTLR]&ARM64_STAGE1_SCTLR_M
			))
				efi_arm64_patch_flush_locked(state);
		}
	}
	/* The shared model drives EL0 shadows or the isolated EL1 bank; only
	 * successful EBS may install it as physical host translation state. */
	if(!error)state->mmu_pending=true;
	efi_arm64_cpu_end(state);
	if(warn){
		if(efi_execution_el1(domain->execution))
			log_warn("EFI Runtime %llu: guest MMU configuration remains isolated until physical handoff",id);
		else log_warn(
			"EFI Runtime %llu: MMU configuration before ExitBootServices is emulated; hardware activation is deferred until handoff",id
		);
		/* Publish eligibility only after the complete synchronous warning.
		 * Concurrent writers may set pending, but cannot publish this flag. */
		if(!efi_arm64_cpu_begin_level(domain,level,&state)){
			state->warning_owner->mmu_write_notified=true;
			efi_arm64_cpu_end(state);
		}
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
	return efi_arm64_cpu_translate_level(domain,ARM64_STAGE1_EL1,address,access,level,false,par);
}

int efi_arm64_cpu_translate_level(
	efi_domain*domain,arm64_stage1_level bank,uint64_t address,
	arm64_stage1_access access,arm64_stage1_level level,bool mmu_disabled,uint64_t*par
){
	if(!par)return EINVAL;
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(domain,bank,&state);
	if(error)return error;
	arm64_stage1_state translated=state->translation;
	if(mmu_disabled)translated.registers[ARM64_STAGE1_SCTLR]&=~ARM64_STAGE1_SCTLR_M;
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
	return efi_arm64_cpu_invalidate_level(domain,ARM64_STAGE1_EL1);
}

int efi_arm64_cpu_invalidate_level(efi_domain*domain,arm64_stage1_level level){
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(domain,level,&state);
	if(error)return error;
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	arm64_stage1_invalidate(&state->translation);
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	error=efi_arm64_native_invalidate_locked(state);
	efi_arm64_cpu_end(state);
	return error;
}

static int hold_level(efi_arm64_cpu_state*state,kexec_plan*plan){
	int error=0;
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
	return error;
}

int efi_arm64_cpu_hold(efi_domain*domain,kexec_plan*plan){
	if(!domain||!plan)return EINVAL;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	unsigned held=0;
	int error=0;
	for(arm64_stage1_level level=ARM64_STAGE1_EL1;level<=ARM64_STAGE1_EL2;level++){
		efi_arm64_cpu_state*state=efi_arm64_cpu_find_level(domain,level);
		if(!state){
			if(level==ARM64_STAGE1_EL1)error=ENODEV;
			break;
		}
		if((error=hold_level(state,plan)))break;
		held|=1U<<level;
	}
	if(error)for(arm64_stage1_level level=ARM64_STAGE1_EL1;level<=ARM64_STAGE1_EL2;level++){
		if(!(held&(1U<<level)))continue;
		efi_arm64_cpu_state*state=efi_arm64_cpu_find_level(domain,level);
		mutex_lock_uninterruptible(&state->lock);
		state->sealed=false;
		mutex_unlock(&state->lock);
	}
	mutex_unlock(&domain->lifecycle_lock);
	return error;
}

void efi_arm64_cpu_unseal(efi_domain*domain){
	if(!domain)return;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	for(arm64_stage1_level level=ARM64_STAGE1_EL1;level<=ARM64_STAGE1_EL2;level++){
		efi_arm64_cpu_state*state=efi_arm64_cpu_find_level(domain,level);
		if(!state)continue;
		mutex_lock_uninterruptible(&state->lock);
		state->sealed=false;
		mutex_unlock(&state->lock);
	}
	mutex_unlock(&domain->lifecycle_lock);
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"
#include"el2-registers.h"
#include"../execution-private.h"

static int finalize_level(efi_domain*domain,arm64_stage1_level level){
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(domain,level,&state);
	if(error)return error;
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	arm64_stage1_invalidate(&state->translation);
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	efi_arm64_cpu_end(state);
	return 0;
}

int efi_arm64_cpu_finalize(efi_domain*domain){
	int error=finalize_level(domain,ARM64_STAGE1_EL1);
	if(error)return error;
	error=finalize_level(domain,ARM64_STAGE1_EL2);
	return error==ENODEV?0:error;
}

static int translated_address(efi_arm64_cpu_state*state,uint64_t address,arm64_stage1_access access,uint64_t*physical){
	const arm64_stage1_context context={.level=efi_arm64_translation_level(state)};
	arm64_stage1_translation result={0};
	int error=arm64_stage1_translate(&state->translation,&efi_arm64_physical_ops,state,address,1,access,&context,&result);
	if(!error)*physical=result.physical;
	return error;
}

static void snapshot(efi_arm64_cpu_state*state,kexec_arm64_mmu*mmu){
	memzero(mmu,sizeof(*mmu));
	mmu->apply=true;
	mmu->sctlr=state->translation.registers[ARM64_STAGE1_SCTLR];
	mmu->ttbr0=state->translation.registers[ARM64_STAGE1_TTBR0];
	mmu->ttbr1=state->translation.registers[ARM64_STAGE1_TTBR1];
	mmu->tcr=state->translation.registers[ARM64_STAGE1_TCR];
	mmu->mair=state->translation.registers[ARM64_STAGE1_MAIR];
}

int efi_arm64_cpu_snapshot(efi_domain*domain,arm64_stage1_level level,kexec_arm64_mmu*mmu){
	if(!domain||!mmu)return EINVAL;
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(domain,level,&state);
	if(error)return error;
	snapshot(state,mmu);
	efi_arm64_cpu_end(state);
	return 0;
}

int efi_arm64_cpu_handoff(efi_domain*domain,kexec_target*target,kexec_arm64_mmu*mmu,mm_pinned_region*bridge){
	return efi_arm64_cpu_handoff_level(domain,ARM64_STAGE1_EL1,target,mmu,bridge);
}

int efi_arm64_cpu_handoff_level(
	efi_domain*domain,arm64_stage1_level level,kexec_target*target,
	kexec_arm64_mmu*mmu,mm_pinned_region*bridge
){
	if(!domain||!target||!mmu)return EINVAL;
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin_level(domain,level,&state);
	if(error)return error;
	memzero(mmu,sizeof(*mmu));
	target->translated=false;
	target->physical_pc=target->physical_sp=0;
	/* ExitBootServices returns in the regime it was called in: firmware's own
	 * identity tables unless the loader replaced them, never a host default. */
	snapshot(state,mmu);
	target->translated=!!(mmu->sctlr&ARM64_STAGE1_SCTLR_M);
	error=translated_address(state,target->pc,ARM64_STAGE1_READ|ARM64_STAGE1_EXECUTE,&target->physical_pc);
	if(!error){
		uint64_t last=0;
		error=translated_address(state,target->sp-1,ARM64_STAGE1_READ|ARM64_STAGE1_WRITE,&last);
		if(!error)target->physical_sp=last+1;
	}
	if(!error&&target->translated&&bridge){
		/* The physical transition island must remain fetchable immediately
		 * after SCTLR.M is set. Reject an unsafe handoff while still reversible. */
		uint64_t start=mm_pinned_phys(bridge),end=start+mm_pinned_size(bridge);
		for(uint64_t address=start;!error&&address<end;address+=PAGE_SIZE){
			uint64_t physical=0;
			error=translated_address(state,address,ARM64_STAGE1_READ|ARM64_STAGE1_EXECUTE,&physical);
			if(!error&&physical!=address)error=ENOTSUP;
		}
	}
	efi_arm64_cpu_end(state);
	return error;
}

int efi_arm64_cpu_capture(
	efi_execution*image,kexec_target*target,
	kexec_arm64_mmu*mmu,mm_pinned_region*bridge
){
	if(!image||!image->domain)return EINVAL;
	arm64_stage1_level level=efi_arm64_cpu_current_level(image);
	int error=efi_arm64_cpu_handoff_level(image->domain,level,target,mmu,bridge);
	if(!error){
		if(level==ARM64_STAGE1_EL2)mmu->vbar=image->arm64_cpu.el2_registers[ARM64_EMULATED_VBAR];
		else mmu->vbar=image->arm64_cpu.registers[ARM64_EMULATED_VBAR];
	}
	return error;
}

int efi_arm64_cpu_apply_handoff(efi_execution*image,kexec_arm64_handoff*handoff,const kexec_arm64_mmu*active){
	if(!image||!handoff||!active)return EINVAL;
	if(efi_arm64_cpu_current_level(image)!=ARM64_STAGE1_EL2)return kexec_arm64_set_mmu(handoff,active);
	kexec_arm64_mmu lower;
	int error=efi_arm64_cpu_snapshot(image->domain,ARM64_STAGE1_EL1,&lower);
	if(error)return error;
	lower.vbar=efi_arm64_cpu_handoff_vbar(image->arm64_cpu.registers[ARM64_EMULATED_VBAR],active->vbar);
	const kexec_arm64_el2_registers upper={
		.hcr=image->arm64_cpu.hcr,
		.sctlr=active->sctlr,
		.tcr=active->tcr,
		.ttbr0=active->ttbr0,
		.mair=active->mair,
		.vbar=active->vbar,
	};
	return kexec_arm64_set_banks(handoff,&lower,&upper);
}

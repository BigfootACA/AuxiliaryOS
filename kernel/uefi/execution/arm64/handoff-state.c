/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"

int efi_arm64_cpu_finalize(efi_domain*domain){
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin(domain,&state);
	if(error)return error;
	uintn_t flags=spinlock_lock_irqsave(&state->translation_lock);
	arm64_stage1_invalidate(&state->translation);
	spinlock_unlock_irqrestore(&state->translation_lock,flags);
	efi_arm64_cpu_end(state);
	return 0;
}

static int translated_address(efi_arm64_cpu_state*state,uint64_t address,arm64_stage1_access access,uint64_t*physical){
	const arm64_stage1_context context={.level=ARM64_STAGE1_EL1};
	arm64_stage1_translation result={0};
	int error=arm64_stage1_translate(&state->translation,&efi_arm64_physical_ops,state,address,1,access,&context,&result);
	if(!error)*physical=result.physical;
	return error;
}

int efi_arm64_cpu_handoff(efi_domain*domain,kexec_target*target,kexec_arm64_mmu*mmu,mm_pinned_region*bridge){
	if(!domain||!target||!mmu)return EINVAL;
	efi_arm64_cpu_state*state;
	int error=efi_arm64_cpu_begin(domain,&state);
	if(error)return error;
	memzero(mmu,sizeof(*mmu));
	target->translated=false;
	target->physical_pc=target->physical_sp=0;
	if(!state->mmu_pending)goto done;
	mmu->apply=true;
	mmu->sctlr=state->translation.registers[ARM64_STAGE1_SCTLR];
	mmu->ttbr0=state->translation.registers[ARM64_STAGE1_TTBR0];
	mmu->ttbr1=state->translation.registers[ARM64_STAGE1_TTBR1];
	mmu->tcr=state->translation.registers[ARM64_STAGE1_TCR];
	mmu->mair=state->translation.registers[ARM64_STAGE1_MAIR];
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
done:
	efi_arm64_cpu_end(state);
	return error;
}

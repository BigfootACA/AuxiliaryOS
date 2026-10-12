/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"cpu-state-private.h"
#include<kernel/core/kexec.h>
#include<reference/current_el.h>
#include<reference/tcr.h>
#include<reference/id_aa64mmfr0.h>

static const char architecture_key;

static void release(efi_domain_attachment*attachment){
	efi_arm64_cpu_state*state=container_of(attachment,efi_arm64_cpu_state,attachment);
	while(state->chunks){
		container_val(chunk,list_first(state->chunks),efi_arm64_table_chunk,node);
		list_obj_strip(&state->chunks,&chunk->node);
		(void)efi_domain_release_region(state->domain,chunk->region);
		free(chunk);
	}
	free(state);
}

static efi_arm64_cpu_state*find(efi_domain*domain){
	efi_domain_attachment*attachment=efi_domain_attachment_find(domain,&architecture_key);
	return attachment?container_of(attachment,efi_arm64_cpu_state,attachment):NULL;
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
	mutex_init(&state->lock,"efi-arm64-cpu");
	arm64_stage1_init(&state->translation);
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
		state->initial[ARM64_STAGE1_SCTLR]=ARM64_STAGE1_SCTLR_RES1|ARM64_STAGE1_SCTLR_M|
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

static int begin(efi_domain*domain,efi_arm64_cpu_state**state){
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

static void end(efi_arm64_cpu_state*state){
	mutex_unlock(&state->domain->lock);
	mutex_unlock(&state->lock);
	mutex_unlock(&state->domain->lifecycle_lock);
}

int efi_arm64_cpu_read(efi_domain*domain,arm64_stage1_register reg,uint64_t*value){
	efi_arm64_cpu_state*state;
	int error=begin(domain,&state);
	if(error)return error;
	error=arm64_stage1_register_read(&state->translation,reg,value);
	end(state);
	return error;
}

int efi_arm64_cpu_write(efi_domain*domain,arm64_stage1_register reg,uint64_t value){
	efi_arm64_cpu_state*state;
	int error=begin(domain,&state);
	if(error)return error;
	/* Native EL0 currently executes the identity view. Only changes with an
	 * unchanged address/permission view can be applied by this backend; a new
	 * TTBR/TCR regime needs the controlled native mapping/interpreter path. */
	if(reg==ARM64_STAGE1_SCTLR){
		uint64_t mutable=ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I;
		if((value&~mutable)!=(state->initial[reg]&~mutable))error=ENOTSUP;
	}else if(reg==ARM64_STAGE1_TTBR0||reg==ARM64_STAGE1_TTBR1){
		if((value&ARM64_STAGE1_PA_MASK&~UINT64_C(1))!=state->initial[reg])error=ENOTSUP;
	}else if(reg==ARM64_STAGE1_TCR||reg==ARM64_STAGE1_MAIR){
		if(value!=state->initial[reg])error=ENOTSUP;
	}else error=EINVAL;
	if(!error)error=arm64_stage1_register_write(&state->translation,reg,value);
	end(state);
	return error;
}

int efi_arm64_cpu_translate(
	efi_domain*domain,uint64_t address,arm64_stage1_access access,
	arm64_stage1_level level,uint64_t*par
){
	if(!par)return EINVAL;
	efi_arm64_cpu_state*state;
	int error=begin(domain,&state);
	if(error)return error;
	error=arm64_stage1_address_translate(&state->translation,&efi_arm64_physical_ops,state,address,access,level);
	if(!error)*par=state->translation.registers[ARM64_STAGE1_PAR];
	end(state);
	return error;
}

int efi_arm64_cpu_invalidate(efi_domain*domain){
	efi_arm64_cpu_state*state;
	int error=begin(domain,&state);
	if(error)return error;
	arm64_stage1_invalidate(&state->translation);
	end(state);
	return 0;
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

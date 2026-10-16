/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"el1-private.h"

static const char el1_key;

static void release_domain(efi_domain_attachment*attachment){
	efi_el1_domain*domain=container_of(attachment,efi_el1_domain,attachment);
	virt_identity_memory_destroy(domain->memory);
	virt_vm_unref(domain->vm);
	free(domain);
}

static efi_el1_domain*prepare_domain(efi_domain*owner){
	efi_domain_attachment*attachment=efi_domain_attachment_find(owner,&el1_key);
	if(attachment)return container_of(attachment,efi_el1_domain,attachment);
	efi_el1_domain*domain=zalloc(sizeof(*domain));
	if(!domain)return NULL;
	virt_engine_info info;
	int error=virt_engine_query(VIRT_ENGINE_AUTO,&info);
	if(error)goto fail;
	domain->vm=virt_vm_create(info.kind,MIN(info.max_ipa_bits,48));
	if(!domain->vm){
		error=errno?:ENOTSUP;
		goto fail;
	}
	domain->memory=virt_identity_memory_create(owner->mm,domain->vm);
	if(!domain->memory){
		error=errno?:ENOMEM;
		goto fail;
	}
	spinlock_init(&domain->ids_lock);
	domain->attachment=(efi_domain_attachment){.key=&el1_key,.release=release_domain};
	if(efi_domain_attachment_install(owner,&domain->attachment)!=EFI_SUCCESS){
		error=ECANCELED;
		goto fail;
	}
	return domain;
fail:
	release_domain(&domain->attachment);
	EPRET(error);
}

int efi_el1_bind(efi_execution*image){
	if(!image||!image->domain)return EINVAL;
	if(image->domain->execution!=EFI_EXECUTION_EL1)return 0;
	efi_el1_thread*thread=zalloc(sizeof(*thread));
	if(!thread)return ENOMEM;
	mutex_lock_uninterruptible(&image->domain->lifecycle_lock);
	thread->domain=prepare_domain(image->domain);
	int error=thread->domain?0:(errno?:ENOMEM);
	if(!error){
		uintn_t flags=spinlock_lock_irqsave(&thread->domain->ids_lock);
		for(thread->id=0;thread->id<ARM64_NATIVE_MAX_VCPUS;thread->id++){
			uint64_t bit=UINT64_C(1)<<(thread->id%64);
			if(thread->domain->ids[thread->id/64]&bit)continue;
			thread->domain->ids[thread->id/64]|=bit;
			break;
		}
		spinlock_unlock_irqrestore(&thread->domain->ids_lock,flags);
		if(thread->id==ARM64_NATIVE_MAX_VCPUS)error=ENOSPC;
	}
	if(!error){
		thread->vcpu=virt_vcpu_create(thread->domain->vm,thread->id);
		if(!thread->vcpu){
			error=errno?:ENOMEM;
			uintn_t flags=spinlock_lock_irqsave(&thread->domain->ids_lock);
			thread->domain->ids[thread->id/64]&=~(UINT64_C(1)<<(thread->id%64));
			spinlock_unlock_irqrestore(&thread->domain->ids_lock,flags);
		}
	}
	mutex_unlock(&image->domain->lifecycle_lock);
	if(error)free(thread);
	else image->el1=thread;
	return error;
}

void efi_el1_release(efi_execution*image){
	efi_el1_thread*thread=image?image->el1:NULL;
	if(!thread)return;
	efi_el1_release_lease(thread);
	image->el1=NULL;
	virt_vcpu_unref(thread->vcpu);
	uintn_t flags=spinlock_lock_irqsave(&thread->domain->ids_lock);
	thread->domain->ids[thread->id/64]&=~(UINT64_C(1)<<(thread->id%64));
	spinlock_unlock_irqrestore(&thread->domain->ids_lock,flags);
	free(thread);
}

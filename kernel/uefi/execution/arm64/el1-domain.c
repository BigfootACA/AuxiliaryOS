/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"el1-private.h"

static const char el1_key;

static int firmware_start(mm_notifier*subscription,const mm_invalidation*range){
	(void)range;
	efi_el1_domain*domain=subscription->private;
	/* Firmware S1 updates retire old translations even when maximum RAM
	 * ownership is unchanged. Republish the same backing before reentry. */
	int error=virt_vm_invalidate_start(domain->vm);
	if(error)virt_vm_invalidate_end(domain->vm);
	return error;
}

static void firmware_end(mm_notifier*subscription,const mm_invalidation*range){
	(void)range;
	efi_el1_domain*domain=subscription->private;
	virt_vm_invalidate_end(domain->vm);
}

static const mm_notifier_ops firmware_ops={.start=firmware_start,.end=firmware_end};

static efi_el1_domain*firmware_domain(efi_domain*owner){
	efi_domain_attachment*attachment=efi_domain_attachment_find(owner,&el1_key);
	return attachment?container_of(attachment,efi_el1_domain,attachment):NULL;
}

efi_el1_domain*efi_el1_domain_find(efi_domain*owner){
	return firmware_domain(owner);
}

virt_vm*efi_el1_firmware_vm(efi_domain*owner){
	efi_el1_domain*domain=firmware_domain(owner);
	return domain?domain->vm:NULL;
}

static void release_domain(efi_domain_attachment*attachment){
	efi_el1_domain*domain=container_of(attachment,efi_el1_domain,attachment);
	mm_notifier_unregister(&domain->firmware_mappings);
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
	int error=virt_engine_query(owner->engine,&info);
	if(error)goto fail;
	if(info.kind!=owner->engine){
		error=EPROTO;
		goto fail;
	}
	domain->vm=virt_vm_create(info.kind,MIN(info.max_ipa_bits,48));
	if(!domain->vm){
		error=errno?:ENOTSUP;
		goto fail;
	}
	error=virt_vm_get_info(domain->vm,&info);
	if(error)goto fail;
	if(info.kind!=owner->engine){
		error=EPROTO;
		goto fail;
	}
	domain->memory=virt_identity_memory_create(owner->physical_mm,domain->vm);
	if(!domain->memory){
		error=errno?:ENOMEM;
		goto fail;
	}
	domain->firmware_mappings=(mm_notifier){
		.ops=&firmware_ops,
		.private=domain,
		.start=VIRT_USER_START,
		.end=VIRT_USER_END,
	};
	if((error=mm_notifier_register(owner->mm,&domain->firmware_mappings)))goto fail;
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
	if(!efi_execution_el1(image->domain->execution))return 0;
	efi_el1_thread*thread=zalloc(sizeof(*thread));
	if(!thread)return ENOMEM;
	if(image->domain->execution==EFI_EXECUTION_NATIVE){
		/* Before the first export, which maps it into the identity tables. */
		int error=efi_native_prepare(image->domain);
		if(error){
			free(thread);
			return error;
		}
		thread->native=true;
		image->el1=thread;
		return 0;
	}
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
	if(thread->native){
		free(thread);
		return;
	}
	virt_vcpu_unref(thread->vcpu);
	arm64_guest_machine_destroy(thread->guest);
	uintn_t flags=spinlock_lock_irqsave(&thread->domain->ids_lock);
	thread->domain->ids[thread->id/64]&=~(UINT64_C(1)<<(thread->id%64));
	spinlock_unlock_irqrestore(&thread->domain->ids_lock,flags);
	free(thread);
}

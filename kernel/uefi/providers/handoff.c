/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"provider-handoff.h"
#include"call-private.h"
#include"../execution/execution-private.h"

typedef enum efi_provider_handoff_phase{
	EFI_PROVIDER_HANDOFF_PREPARED,
	EFI_PROVIDER_HANDOFF_DRAINING,
	EFI_PROVIDER_HANDOFF_DRAINED,
	EFI_PROVIDER_HANDOFF_COMMITTING,
}efi_provider_handoff_phase;

typedef struct efi_provider_handoff_record{
	efi_provider_instance*instance;
	void*prepared;
	bool started;
}efi_provider_handoff_record;

struct efi_provider_handoff{
	efi_domain*domain;
	size_t count;
	efi_provider_handoff_phase phase;
	efi_provider_handoff_record records[EFI_PROVIDER_COUNT];
};

static bool complete_ops(const efi_provider_handoff_ops*ops){
	return ops&&ops->prepare&&ops->drain&&ops->rollback&&ops->release&&ops->commit;
}

int efi_providers_handoff_prepare(efi_domain*domain,efi_provider_handoff**out){
	if(!domain||!out)return EINVAL;
	*out=NULL;
	efi_provider_handoff*handoff=zalloc(sizeof(*handoff));
	if(!handoff)return ENOMEM;
	handoff->domain=efi_domain_ref(domain);
	int error=0;
	mutex_lock_uninterruptible(&domain->provider_lock);
	mutex_lock_uninterruptible(&domain->lock);
	if(!efi_event_live(domain))error=ECANCELED;
	for(list*l=list_first(domain->providers);l&&!error;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(!instance->ready||!instance->ops->handoff)continue;
		if(!complete_ops(instance->ops->handoff))error=ENOTSUP;
		else if((instance->calls&&!instance->ops->handoff_calls)||instance->handoff_reserved)error=EBUSY;
		else if(handoff->count==ARRAY_SIZE(handoff->records)||domain->provider_calls==SIZE_MAX)error=EOVERFLOW;
		else{
			instance->handoff_reserved=true;
			instance->calls++;
			domain->provider_calls++;
			handoff->records[handoff->count++].instance=instance;
		}
	}
	mutex_unlock(&domain->lock);
	mutex_unlock(&domain->provider_lock);
	for(size_t i=0;i<handoff->count&&!error;i++){
		efi_provider_handoff_record*record=handoff->records+i;
		if(record->instance->ops->handoff_calls)mutex_lock_uninterruptible(&record->instance->call_lock);
		error=record->instance->ops->handoff->prepare(domain,record->instance->state,&record->prepared);
		if(record->instance->ops->handoff_calls)mutex_unlock(&record->instance->call_lock);
	}
	if(error){
		(void)efi_providers_handoff_release(handoff);
		return error;
	}
	*out=handoff;
	return 0;
}

int efi_providers_handoff_drain(efi_provider_handoff*handoff){
	if(!handoff||handoff->phase!=EFI_PROVIDER_HANDOFF_PREPARED)return EINVAL;
	handoff->phase=EFI_PROVIDER_HANDOFF_DRAINING;
	for(size_t i=0;i<handoff->count;i++){
		efi_provider_handoff_record*record=handoff->records+i;
		record->started=true;
		int error=record->instance->ops->handoff->drain(handoff->domain,record->instance->state,record->prepared);
		if(error)return error;
	}
	handoff->phase=EFI_PROVIDER_HANDOFF_DRAINED;
	return 0;
}

int efi_providers_handoff_rollback(efi_provider_handoff*handoff){
	if(!handoff)return 0;
	if(handoff->phase==EFI_PROVIDER_HANDOFF_COMMITTING)return EBUSY;
	int error=0;
	for(size_t i=handoff->count;i;i--){
		efi_provider_handoff_record*record=handoff->records+i-1;
		if(!record->started)continue;
		int result=record->instance->ops->handoff->rollback(handoff->domain,record->instance->state,record->prepared);
		if(result){
			if(!error)error=result;
		}else record->started=false;
	}
	if(!error)handoff->phase=EFI_PROVIDER_HANDOFF_PREPARED;
	return error;
}

int efi_providers_handoff_release(efi_provider_handoff*handoff){
	if(!handoff)return 0;
	if(handoff->phase==EFI_PROVIDER_HANDOFF_COMMITTING)return EBUSY;
	/* Release may move a failed hardware lease to independent device-owned
	 * recovery. That keeps DMA memory alive while allowing Runtime teardown. */
	(void)efi_providers_handoff_rollback(handoff);
	int error=0;
	for(size_t i=handoff->count;i;i--){
		efi_provider_handoff_record*record=handoff->records+i-1;
		efi_provider_instance*instance=record->instance;
		error=instance->ops->handoff->release(handoff->domain,instance->state,record->prepared);
		if(error)return error;
		record->prepared=NULL;
		record->started=false;
	}
	efi_domain*domain=handoff->domain;
	mutex_lock_uninterruptible(&domain->provider_lock);
	mutex_lock_uninterruptible(&domain->lock);
	for(size_t i=0;i<handoff->count;i++){
		efi_provider_instance*instance=handoff->records[i].instance;
		instance->handoff_reserved=false;
		instance->calls--;
		domain->provider_calls--;
	}
	mutex_unlock(&domain->lock);
	mutex_unlock(&domain->provider_lock);
	efi_domain_unref(domain);
	free(handoff);
	return 0;
}

int efi_providers_handoff_commit(efi_provider_handoff*handoff){
	if(!handoff||handoff->phase!=EFI_PROVIDER_HANDOFF_DRAINED)return EINVAL;
	handoff->phase=EFI_PROVIDER_HANDOFF_COMMITTING;
	for(size_t i=0;i<handoff->count;i++){
		efi_provider_handoff_record*record=handoff->records+i;
		if(!record->started)return EINVAL;
		int error=record->instance->ops->handoff->commit(handoff->domain,record->instance->state,record->prepared);
		if(error)return error;
	}
	return 0;
}

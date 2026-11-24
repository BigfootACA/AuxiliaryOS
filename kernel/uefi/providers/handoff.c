/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"provider-handoff.h"
#include"call-private.h"
#include"../execution/execution-private.h"
#include<kernel/time/timer.h>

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

static uint64_t deadline_after(uint64_t timeout_ms){
	if(!timeout_ms)return 0;
	uint64_t now=timer_read_milliseconds();
	return timeout_ms>UINT64_MAX-now?UINT64_MAX:now+timeout_ms;
}

static int lock_until(mutex*lock,uint64_t deadline){
	if(!deadline)return mutex_lock_uninterruptible(lock);
	uint64_t now=timer_read_milliseconds();
	if(now>=deadline)return ETIMEDOUT;
	return mutex_lock_uninterruptible_timeout(lock,deadline-now);
}

int efi_providers_handoff_prepare_timeout(
	efi_domain*domain,uint64_t timeout_ms,efi_provider_handoff**out
){
	if(!domain||!out)return EINVAL;
	*out=NULL;
	efi_provider_handoff*handoff=zalloc(sizeof(*handoff));
	if(!handoff)return ENOMEM;
	handoff->domain=efi_domain_ref(domain);
	uint64_t deadline=deadline_after(timeout_ms);
	int error=0;
	if((error=lock_until(&domain->provider_lock,deadline)))goto fail;
	if((error=lock_until(&domain->lock,deadline))){
		mutex_unlock(&domain->provider_lock);
		goto fail;
	}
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
		if(record->instance->ops->handoff_calls&&!record->instance->ops->concurrent_calls&&
			(error=lock_until(&record->instance->call_lock,deadline)))break;
		error=record->instance->ops->handoff->prepare(domain,record->instance->state,&record->prepared);
		if(record->instance->ops->handoff_calls&&!record->instance->ops->concurrent_calls)
			mutex_unlock(&record->instance->call_lock);
	}
	if(error){
		int release=efi_providers_handoff_release(handoff);
		if(release)return release;
		return error;
	}
	*out=handoff;
	return 0;
fail:
	efi_domain_unref(domain);
	free(handoff);
	return error;
}

int efi_providers_handoff_prepare(efi_domain*domain,efi_provider_handoff**out){
	return efi_providers_handoff_prepare_timeout(domain,EFI_PROVIDER_HANDOFF_TIMEOUT_MS,out);
}

int efi_providers_handoff_drain_timeout(efi_provider_handoff*handoff,uint64_t timeout_ms){
	if(!handoff||handoff->phase!=EFI_PROVIDER_HANDOFF_PREPARED)return EINVAL;
	handoff->phase=EFI_PROVIDER_HANDOFF_DRAINING;
	uint64_t deadline=deadline_after(timeout_ms);
	for(size_t i=0;i<handoff->count;i++){
		if(timeout_ms&&timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		efi_provider_handoff_record*record=handoff->records+i;
		record->started=true;
		int error=record->instance->ops->handoff->drain(handoff->domain,record->instance->state,record->prepared);
		if(error)return error;
	}
	handoff->phase=EFI_PROVIDER_HANDOFF_DRAINED;
	return 0;
}

int efi_providers_handoff_drain(efi_provider_handoff*handoff){
	return efi_providers_handoff_drain_timeout(handoff,0);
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
		int result = instance->ops->handoff->release(handoff->domain,
			instance->state, record->prepared);
		if (result && !error)
			error = result;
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
		if(instance->calls)wait_queue_wake_all(&instance->calls_wait);
		domain->provider_calls--;
	}
	mutex_unlock(&domain->lock);
	mutex_unlock(&domain->provider_lock);
	for(size_t i=0;i<handoff->count;i++)
		efi_provider_call_finished(domain,handoff->records[i].instance);
	efi_domain_unref(domain);
	free(handoff);
	return error;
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

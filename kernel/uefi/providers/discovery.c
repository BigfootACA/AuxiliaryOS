/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-provider-discovery"
#include"discovery.h"
#include"provider-private.h"
#include<kernel/core/log.h>
#include<kernel/task/handoff.h>
#include<kernel/fs/mount-generation.h>
#include<kernel/storage/block-registry.h>
#include<kernel/crypt/hwrng.h>
#ifdef CONFIG_SELFTEST
#include<kernel/tests/selftest.h>
#endif

#define EFI_PROVIDER_DISCOVERY_RETRY_MS 100U
#define EFI_PROVIDER_DISCOVERY_RETRY_MAX_MS 10000U
/* Seven delays that double up to the cap, then eight at the cap. */
#define EFI_PROVIDER_DISCOVERY_RETRIES 15U

/* Every listed domain has a live worker reference; observers never need temporary refs. */
static spinlock discovery_registry_lock=spinlock_initiator;
static list*discovery_domains;

void efi_provider_discovery_init(efi_domain*domain){
	mutex_init(&domain->discovery_lifecycle_lock,"efi-discovery-lifecycle");
	spinlock_init(&domain->discovery_lock);
	domain->discovery_wait=(wait_queue)wait_queue_initiator("efi-discovery");
}

bool efi_provider_discovery_current(efi_domain*domain){
	if(!domain)return false;
	task*current=task_current();
	uintn_t flags=spinlock_lock_irqsave(&domain->discovery_lock);
	bool own=domain->discovery_present&&domain->discovery_task==current;
	spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
	return own;
}

void efi_provider_discovery_schedule(efi_domain*domain){
	if(!domain)return;
	uintn_t flags=spinlock_lock_irqsave(&domain->discovery_lock);
	bool ready=domain->discovery_present&&!domain->discovery_stopping&&
		__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE;
	if(ready){
		domain->discovery_pending=true;
		domain->discovery_retry_ms=0;
		domain->discovery_retries=0;
	}
	spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
	if(ready)wait_queue_wake_all(&domain->discovery_wait);
}

void efi_provider_discovery_changed_except(efi_domain*self){
	uintn_t flags=spinlock_lock_irqsave(&discovery_registry_lock);
	for(list*l=list_first(discovery_domains);l;l=list_next(l)){
		container_val(domain,l,efi_domain,discovery_node);
		if(domain!=self)efi_provider_discovery_schedule(domain);
	}
	spinlock_unlock_irqrestore(&discovery_registry_lock,flags);
}

void efi_provider_discovery_changed(void){
	efi_provider_discovery_changed_except(NULL);
}

static void blocks_changed(uint64_t generation,uint64_t id,blk_registry_event event){
	(void)generation;
	(void)id;
	(void)event;
	efi_provider_discovery_changed();
}

REGISTER_MOUNT_OBSERVER(efi_provider_discovery_changed);
REGISTER_BLOCK_OBSERVER(efi_providers,blocks_changed);
REGISTER_HWRNG_OBSERVER(efi_providers,efi_provider_discovery_changed);

static bool retryable(int error){
	switch(error){
		case EAGAIN:case EBUSY:case ENOMEM:case ESTALE:return true;
		default:return false;
	}
}

/*
 * Ask for another round unless an event already has. Returns true once, when the
 * rounds are used up: only an event starts them again.
 */
static bool discovery_retry_locked(efi_domain*domain,int error){
	bool abandoned=error==EINTR,again=abandoned||retryable(error);
	if(domain->discovery_stopping)return false;
	if(!error)domain->discovery_retries=0;
	uint64_t delay=EFI_PROVIDER_DISCOVERY_RETRY_MS;
	/* While a handoff is pending the next round, event or retry, goes through a wait that parks this thread. */
	if(sched_handoff_pending()){
		if(again)domain->discovery_pending=true;
		domain->discovery_retry_ms=delay;
		return false;
	}
	if(!again||domain->discovery_pending)return false;
	/* A round cut short is still owed and does not count against the rounds. */
	if(!abandoned){
		if(domain->discovery_retries>EFI_PROVIDER_DISCOVERY_RETRIES)return false;
		if(domain->discovery_retries==EFI_PROVIDER_DISCOVERY_RETRIES){
			domain->discovery_retries++;
			return true;
		}
		delay<<=MIN(domain->discovery_retries,7U);
		delay=MIN(delay,EFI_PROVIDER_DISCOVERY_RETRY_MAX_MS);
		domain->discovery_retries++;
	}
	domain->discovery_pending=true;
	domain->discovery_retry_ms=delay;
	return false;
}

#ifdef CONFIG_FULL_SELFTEST
bool efi_provider_discovery_test_retry(efi_domain*domain,int error){
	return discovery_retry_locked(domain,error);
}
#endif

static void discovery_release(efi_domain*domain){
	uintn_t registry_flags=spinlock_lock_irqsave(&discovery_registry_lock);
	spinlock_lock(&domain->discovery_lock);
	if(domain->discovery_registered){
		list_obj_strip(&discovery_domains,&domain->discovery_node);
		domain->discovery_registered=false;
	}
	task*pin=domain->discovery_task;
	domain->discovery_task=NULL;
	domain->discovery_present=false;
	domain->discovery_running=false;
	domain->discovery_pending=false;
	spinlock_unlock(&domain->discovery_lock);
	spinlock_unlock_irqrestore(&discovery_registry_lock,registry_flags);
	if(pin)task_put(pin);
	wait_queue_wake_all(&domain->discovery_wait);
	/* A last image may have deferred destruction while external provider calls were active. */
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_DYING)(void)efi_domain_destroy(domain);
	/* No domain access after releasing the worker's final lifetime pin. */
	efi_domain_unref(domain);
}

static int discovery_worker(void*data){
	efi_domain*domain=data;
	int last_error=0;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&domain->discovery_lock);
		while(!domain->discovery_stopping&&!domain->discovery_pending&&
			__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE){
			if(sched_handoff_wait(&domain->discovery_wait,&domain->discovery_lock,&flags,0)){
				spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
				task_yield();
				flags=spinlock_lock_irqsave(&domain->discovery_lock);
			}
		}
		if(domain->discovery_stopping||__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
			spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
			break;
		}
		if(domain->discovery_retry_ms){
			int r=sched_handoff_wait(
				&domain->discovery_wait,&domain->discovery_lock,&flags,domain->discovery_retry_ms
			);
			domain->discovery_retry_ms=0;
			spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
			if(r&&r!=ETIMEDOUT)task_yield();
			continue;
		}
		domain->discovery_pending=false;
		domain->discovery_running=true;
		spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
		int r=efi_providers_refresh_background(domain);
		bool live=__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE;
		if(live)(void)efi_dispatcher_ensure(domain);
		if(live&&r&&r!=ECANCELED&&r!=EAGAIN&&r!=EBUSY&&r!=EINTR&&r!=last_error)
			log_warn("Runtime %"FMT_U64" provider discovery failed: %s",domain->id,strerror(r));
		last_error=r;
		flags=spinlock_lock_irqsave(&domain->discovery_lock);
		domain->discovery_running=false;
		bool give_up=discovery_retry_locked(domain,r);
		spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
		if(give_up)log_warn(
			"Runtime %"FMT_U64" provider discovery stops retrying until something changes: %s, disk %s: %s",
			domain->id,strerror(r),domain->discovery_retry_disk[0]?domain->discovery_retry_disk:"none",
			strerror(domain->discovery_retry_error)
		);
		wait_queue_wake_all(&domain->discovery_wait);
	}
	discovery_release(domain);
	return 0;
}

int efi_provider_discovery_start(efi_domain*domain){
	if(!domain)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&domain->discovery_lock);
	bool ready=domain->discovery_present&&!domain->discovery_stopping&&
		__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE;
	spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
	if(ready)return 0;
	int r=0;
	task*worker=NULL;
	bool referenced=false;
	mutex_lock_uninterruptible(&domain->discovery_lifecycle_lock);
	mutex_lock_uninterruptible(&domain->lock);
	bool enabled=domain->tables&&domain->state==EFI_DOMAIN_LIVE;
	mutex_unlock(&domain->lock);
	if(!enabled){
		r=ECANCELED;
		goto done;
	}
	flags=spinlock_lock_irqsave(&domain->discovery_lock);
	bool present=domain->discovery_present;
	spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
	if(present)goto done;
	efi_domain_ref(domain);
	referenced=true;
	worker=task_create_kernel("efi-discovery",discovery_worker,domain);
	if(!worker){
		r=errno?:ENOMEM;
		goto done;
	}
	(void)task_set_oom_score_adj(worker,OOM_SCORE_ADJ_MIN);
	uintn_t registry_flags=spinlock_lock_irqsave(&discovery_registry_lock);
	spinlock_lock(&domain->discovery_lock);
	domain->discovery_task=task_get(worker);
	domain->discovery_present=true;
	domain->discovery_stopping=false;
	domain->discovery_pending=true;
	domain->discovery_running=false;
	domain->discovery_retry_ms=0;
	domain->discovery_registered=true;
	list_obj_add(&discovery_domains,&domain->discovery_node);
	spinlock_unlock(&domain->discovery_lock);
	spinlock_unlock_irqrestore(&discovery_registry_lock,registry_flags);
	if((r=task_start(worker))){
		/* This task has never run, so remove its publication before dropping the ref. */
		registry_flags=spinlock_lock_irqsave(&discovery_registry_lock);
		spinlock_lock(&domain->discovery_lock);
		list_obj_strip(&discovery_domains,&domain->discovery_node);
		domain->discovery_registered=false;
		domain->discovery_present=false;
		domain->discovery_pending=false;
		domain->discovery_task=NULL;
		spinlock_unlock(&domain->discovery_lock);
		spinlock_unlock_irqrestore(&discovery_registry_lock,registry_flags);
		task_put(worker);
		task_free(worker);
	}else referenced=false;
done:
	mutex_unlock(&domain->discovery_lifecycle_lock);
	if(referenced)efi_domain_unref(domain);
	return r;
}

void efi_provider_discovery_request_stop(efi_domain*domain){
	if(!domain)return;
	uintn_t flags=spinlock_lock_irqsave(&domain->discovery_lock);
	domain->discovery_stopping=true;
	domain->discovery_pending=false;
	spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
	wait_queue_wake_all(&domain->discovery_wait);
}

void efi_provider_discovery_stop(efi_domain*domain){
	if(!domain)return;
	/* Nested disposal in a worker must never join the task that is doing the disposal. */
	if(efi_provider_discovery_current(domain)){
		efi_provider_discovery_request_stop(domain);
		return;
	}
#ifdef CONFIG_SELFTEST
	if(domain->test_discovery_stop_hook)
		domain->test_discovery_stop_hook(domain->test_discovery_stop_data);
#endif
	mutex_lock_uninterruptible(&domain->discovery_lifecycle_lock);
	efi_provider_discovery_request_stop(domain);
	uintn_t flags=spinlock_lock_irqsave(&domain->discovery_lock);
#ifdef CONFIG_SELFTEST
	selftest_wait wait=selftest_wait_begin("EFI provider discovery stop",__FILE__,__LINE__);
#endif
	while(domain->discovery_present){
#ifdef CONFIG_SELFTEST
		int r=wait_queue_wait_guarded_irqsave_timeout(
			&domain->discovery_wait,&domain->discovery_lock,&flags,100
		);
		selftest_wait_check(&wait,true,"discovery still present");
		if(r&&r!=ETIMEDOUT){
			spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&domain->discovery_lock);
		}
#else
		if(wait_queue_wait_guarded_irqsave(&domain->discovery_wait,&domain->discovery_lock,&flags)){
			spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&domain->discovery_lock);
		}
#endif
	}
	spinlock_unlock_irqrestore(&domain->discovery_lock,flags);
	mutex_unlock(&domain->discovery_lifecycle_lock);
}

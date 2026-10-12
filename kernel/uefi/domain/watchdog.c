/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-watchdog"
#include"watchdog.h"
#include"event-private.h"
#include<kernel/core/log.h>
#include<kernel/task/handoff.h>

#define WATCHDOG_UNITS_PER_SECOND UINT64_C(10000000)
#define WATCHDOG_UNITS_PER_MS UINT64_C(10000)
#define WATCHDOG_TEXT_BYTES 96U

typedef struct watchdog_state{
	efi_domain_attachment attachment;
	efi_domain*domain;
	spinlock lock;
	wait_queue wait;
	task*worker;
	unsigned refs;
	efi_watchdog_info info;
	void*data;
	bool stop;
}watchdog_state;

static const char watchdog_key;

typedef enum watchdog_reason{
	WATCHDOG_STOPPED,
	WATCHDOG_EXPIRED,
	WATCHDOG_CLOCK_FAILED,
	WATCHDOG_WAIT_FAILED,
}watchdog_reason;

static const char*reason_text(watchdog_reason reason){
	switch(reason){
		case WATCHDOG_EXPIRED:return "expired";
		case WATCHDOG_CLOCK_FAILED:return "clock failed";
		case WATCHDOG_WAIT_FAILED:return "wait failed";
		case WATCHDOG_STOPPED:return "stopped";
	}
	return "failed";
}

static void state_put(watchdog_state*state){
	if(__atomic_sub_fetch(&state->refs,1,__ATOMIC_ACQ_REL))return;
	free(state->data);
	free(state);
}

static void finish_worker(watchdog_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	task*pin=state->worker;
	state->worker=NULL;
	state->info.worker_present=false;
	wait_queue_wake_all(&state->wait);
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(pin)task_put(pin);
}

static void diagnostic_text(const watchdog_state*state,char*text){
	size_t at=0;
	for(size_t offset=0;offset+sizeof(char16)<=state->info.data_size&&at+1<WATCHDOG_TEXT_BYTES;offset+=sizeof(char16)){
		char16 character;
		memcpy(&character,(uint8_t*)state->data+offset,sizeof(character));
		if(!character)break;
		text[at++]=character>=' '&&character<='~'?(char)character:'?';
	}
	text[at]=0;
}

static int watchdog_worker(void*context){
	watchdog_state*state=context;
	efi_domain*domain=state->domain;
	watchdog_reason reason=WATCHDOG_STOPPED;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	for(;;){
		if(state->stop||!efi_event_live(domain))break;
		uint64_t now=0,delay=0;
		if(state->info.armed){
			bool clock_failed=!efi_event_now(&now);
			if(clock_failed||now>=state->info.deadline){
				state->info.armed=false;
				state->info.firing=true;
				state->info.generation++;
				reason=clock_failed?WATCHDOG_CLOCK_FAILED:WATCHDOG_EXPIRED;
				break;
			}
			uint64_t remaining=state->info.deadline-now;
			delay=remaining/WATCHDOG_UNITS_PER_MS+!!(remaining%WATCHDOG_UNITS_PER_MS);
		}
		int error=sched_handoff_wait(&state->wait,&state->lock,&flags,delay);
		if(error&&error!=ETIMEDOUT&&!state->stop&&efi_event_live(domain)){
			state->info.armed=false;
			state->info.firing=true;
			state->info.generation++;
			reason=WATCHDOG_WAIT_FAILED;
			break;
		}
	}
	spinlock_unlock_irqrestore(&state->lock,flags);
	/* Release the owner's stop wait before termination can acquire lifecycle
	 * and remove this attachment. Our own state/domain references keep every
	 * diagnostic byte live until the termination call has returned. */
	finish_worker(state);
	if(reason!=WATCHDOG_STOPPED){
		char text[WATCHDOG_TEXT_BYTES];
		diagnostic_text(state,text);
		log_warn(
			"Runtime %"FMT_U64" watchdog %s: code 0x%llx data %zu bytes '%s'",
			domain->id,reason_text(reason),(unsigned long long)state->info.code,state->info.data_size,text
		);
		(void)efi_domain_terminate(domain);
	}
	state_put(state);
	efi_domain_unref(domain);
	return 0;
}

static int start_worker(watchdog_state*state){
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	bool present=state->info.worker_present;
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(present)return 0;
	efi_domain_ref(state->domain);
	__atomic_add_fetch(&state->refs,1,__ATOMIC_RELAXED);
	task*worker=task_create_kernel("efi-watchdog",watchdog_worker,state);
	if(!worker){
		state_put(state);
		efi_domain_unref(state->domain);
		return errno?:ENOMEM;
	}
	(void)task_set_oom_score_adj(worker,OOM_SCORE_ADJ_MIN);
	flags=spinlock_lock_irqsave(&state->lock);
	state->worker=task_get(worker);
	state->info.worker_present=true;
	spinlock_unlock_irqrestore(&state->lock,flags);
	int error=task_start(worker);
	if(error){
		finish_worker(state);
		task_free(worker);
		state_put(state);
		efi_domain_unref(state->domain);
	}
	return error;
}

static void release(efi_domain_attachment*attachment){
	watchdog_state*state=container_of(attachment,watchdog_state,attachment);
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	state->stop=true;
	state->info.armed=false;
	wait_queue_wake_all(&state->wait);
	while(state->info.worker_present){
		int error=wait_queue_wait_guarded_irqsave(&state->wait,&state->lock,&flags);
		if(error){
			spinlock_unlock_irqrestore(&state->lock,flags);
			task_yield();
			flags=spinlock_lock_irqsave(&state->lock);
		}
	}
	spinlock_unlock_irqrestore(&state->lock,flags);
	state_put(state);
}

static watchdog_state*find(efi_domain*domain){
	efi_domain_attachment*attachment=efi_domain_attachment_find(domain,&watchdog_key);
	return attachment?container_of(attachment,watchdog_state,attachment):NULL;
}

static efi_status payload_valid(uint64_t timeout,uint64_t code,const void*data,size_t size){
	if(!timeout)return EFI_SUCCESS;
	if(code<=UINT16_MAX||timeout>UINT64_MAX/WATCHDOG_UNITS_PER_SECOND)return EFI_INVALID_PARAMETER;
	if(size>EFI_WATCHDOG_DATA_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(!size)return EFI_SUCCESS;
	if(!data)return EFI_INVALID_PARAMETER;
	for(size_t offset=0;offset+sizeof(char16)<=size;offset+=sizeof(char16)){
		char16 character;
		memcpy(&character,(const uint8_t*)data+offset,sizeof(character));
		if(!character)return EFI_SUCCESS;
	}
	return EFI_INVALID_PARAMETER;
}

efi_status efi_watchdog_set(efi_domain*domain,uint64_t timeout,uint64_t code,const void*data,size_t size){
	if(!domain)return EFI_INVALID_PARAMETER;
	efi_status status=payload_valid(timeout,code,data,size);
	if(status!=EFI_SUCCESS)return status;
	uint64_t now=0,delta=timeout*WATCHDOG_UNITS_PER_SECOND;
	if(timeout){
		if(!efi_event_now(&now))return EFI_DEVICE_ERROR;
		if(delta>UINT64_MAX-now)return EFI_INVALID_PARAMETER;
	}
	void*copy=NULL;
	if(timeout&&size){
		if(!(copy=malloc(size)))return EFI_OUT_OF_RESOURCES;
		memcpy(copy,data,size);
	}
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	if(!efi_event_live(domain)){
		status=EFI_ABORTED;
		goto done;
	}
	watchdog_state*state=find(domain);
	if(!state&&timeout){
		if(!(state=zalloc(sizeof(*state)))){
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		state->refs=1;
		state->domain=domain;
		state->attachment.key=&watchdog_key;
		state->attachment.release=release;
		spinlock_init(&state->lock);
		state->wait=(wait_queue)wait_queue_initiator("efi-watchdog");
		status=efi_domain_attachment_install(domain,&state->attachment);
		if(status!=EFI_SUCCESS){
			state_put(state);
			goto done;
		}
	}
	if(!state)goto done;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	bool firing=state->info.firing;
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(firing){
		status=EFI_ABORTED;
		goto done;
	}
	if(timeout&&start_worker(state)){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	if(timeout){
		if(!efi_event_now(&now)){
			status=EFI_DEVICE_ERROR;
			goto done;
		}
		if(delta>UINT64_MAX-now){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	flags=spinlock_lock_irqsave(&state->lock);
	if(state->info.firing||!efi_event_live(domain))status=EFI_ABORTED;
	else{
		void*previous=state->data;
		state->data=copy;
		copy=previous;
		state->info.code=timeout?code:0;
		state->info.data_size=timeout?size:0;
		state->info.deadline=timeout?now+delta:0;
		state->info.armed=timeout!=0;
		state->info.generation++;
		wait_queue_wake_all(&state->wait);
	}
	spinlock_unlock_irqrestore(&state->lock,flags);
done:
	mutex_unlock(&domain->lifecycle_lock);
	free(copy);
	return status;
}

efi_status efi_watchdog_query(efi_domain*domain,efi_watchdog_info*info,void*data,size_t capacity){
	if(!domain||!info||(!data&&capacity))return EFI_INVALID_PARAMETER;
	memzero(info,sizeof(*info));
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	efi_status status=efi_event_live(domain)?EFI_SUCCESS:EFI_ABORTED;
	watchdog_state*state=find(domain);
	if(state){
		uintn_t flags=spinlock_lock_irqsave(&state->lock);
		*info=state->info;
		if(status==EFI_SUCCESS&&data){
			if(capacity<info->data_size)status=EFI_BUFFER_TOO_SMALL;
			else if(info->data_size)memcpy(data,state->data,info->data_size);
		}
		spinlock_unlock_irqrestore(&state->lock,flags);
	}
	mutex_unlock(&domain->lifecycle_lock);
	return status;
}

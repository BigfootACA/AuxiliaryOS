/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"timer-private.h"
#include"../provider-handoff.h"

typedef struct efi_timer_handoff{
	bool paused;
	bool restored;
}efi_timer_handoff;

static int prepare(efi_domain*domain,void*data,void**output){
	efi_timer_state*state=data;
	efi_timer_handoff*snapshot=zalloc(sizeof(*snapshot));
	if(!snapshot)return ENOMEM;
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	snapshot->paused=state->paused;
	state->paused=true;
	state->prepared=true;
	state->soft=false;
	efi_domain_event*source=efi_timer_source_pin_locked(state);
	spinlock_unlock_irqrestore(&state->lock,flags);
	if(source){
		efi_notification_source_reset(domain,source);
		efi_event_release(domain,source);
	}
	wait_queue_wake_all(&state->wait);
	*output=snapshot;
	return 0;
}

static int drain(efi_domain*domain,void*data,void*prepared){
	(void)domain;
	(void)data;
	return prepared?0:EINVAL;
}

static int rollback(efi_domain*domain,void*data,void*prepared){
	(void)domain;
	efi_timer_state*state=data;
	efi_timer_handoff*snapshot=prepared;
	if(!snapshot||snapshot->restored)return 0;
	uint64_t now=0;
	bool clock=efi_event_now(&now);
	uintn_t flags=spinlock_lock_irqsave(&state->lock);
	state->prepared=false;
	state->paused=snapshot->paused;
	state->soft=false;
	if(state->period){
		if(!clock||state->period>UINT64_MAX-now)state->period=0;
		else state->deadline=state->not_before=now+state->period;
	}
	snapshot->restored=true;
	spinlock_unlock_irqrestore(&state->lock,flags);
	efi_timer_release_retired(state);
	wait_queue_wake_all(&state->wait);
	return 0;
}

static int release(efi_domain*domain,void*data,void*prepared){
	(void)rollback(domain,data,prepared);
	free(prepared);
	return 0;
}

static int commit(efi_domain*domain,void*data,void*prepared){
	(void)domain;
	(void)data;
	return prepared?0:EINVAL;
}

const efi_provider_handoff_ops efi_timer_handoff_ops={
	.prepare=prepare,
	.drain=drain,
	.rollback=rollback,
	.release=release,
	.commit=commit,
};

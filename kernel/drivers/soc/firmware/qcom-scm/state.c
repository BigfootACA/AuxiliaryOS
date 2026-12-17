/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include"tzmem.h"
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<platform.h>

static spinlock qcom_scm_state_lock=spinlock_initiator;
static qcom_scm_state*qcom_scm_active;

qcom_scm_state*qcom_scm_state_get(bool require_ready){
	qcom_scm_state*scm;
	uintn_t flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	scm=qcom_scm_active;
	if(scm&&require_ready&&(!scm->ready||scm->removing))scm=NULL;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
	return scm;
}

qcom_scm_state*qcom_scm_state_acquire(bool require_ready){
	qcom_scm_state*scm;
	uintn_t flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	scm=qcom_scm_active;
	if(scm&&((require_ready&&(!scm->ready||scm->removing))||scm->active_calls==UINT_MAX))scm=NULL;
	if(scm)scm->active_calls++;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
	return scm;
}

void qcom_scm_state_release(qcom_scm_state*scm){
	bool idle=false;
	uintn_t flags;
	if(unlikely(!scm))return;
	flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	if(unlikely(!scm->active_calls))WARN_ON(true);
	else if(!--scm->active_calls&&scm->removing)idle=true;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
	if(idle)complete(&scm->idle);
}

int qcom_scm_state_publish(qcom_scm_state*scm){
	uintn_t flags;
	if(unlikely(!scm))return EINVAL;
	flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	if(qcom_scm_active){
		spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
		return EBUSY;
	}
	qcom_scm_active=scm;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
	return 0;
}

void qcom_scm_state_unpublish(qcom_scm_state*scm){
	uintn_t flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	if(qcom_scm_active==scm)qcom_scm_active=NULL;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
}

void qcom_scm_state_set_ready(qcom_scm_state*scm,bool ready){
	uintn_t flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	scm->ready=ready;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
}

void qcom_scm_state_quiesce(qcom_scm_state*scm){
	bool idle;
	int r;
	uintn_t flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	scm->ready=false;
	scm->removing=true;
	idle=scm->active_calls==0;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
	if(idle)complete(&scm->idle);
	do{
		r=wait_for_completion(&scm->idle);
	}while(r==EINTR);
}

int qcom_scm_state_close_for_handoff(qcom_scm_state*scm){
	int r=0;
	uintn_t flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	if(__atomic_load_n(&scm->waitq_waiters,__ATOMIC_ACQUIRE))r=EBUSY;
	else if(scm->active_calls)r=EAGAIN;
	else scm->ready=false,scm->removing=true;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
	return r;
}

void qcom_scm_handoff_retain(qcom_scm_state*scm,const char*owner){
	uintn_t flags;
	if(!scm)return;
	flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	if(!scm->handoff_retained)scm->handoff_retained=owner?:"a TZ client";
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
}

void qcom_scm_state_resume(qcom_scm_state*scm){
	uintn_t flags;
	completion_reinit(&scm->idle);
	flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	scm->removing=false;
	scm->ready=true;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
}

int qcom_tzmem_state_register(qcom_scm_state*scm,qcom_tzmem_pool*pool,bool internal){
	uintn_t flags;
	int r=0;
	if(unlikely(!scm||!pool))return EINVAL;
	flags=spinlock_lock_irqsave(&scm->tzmem_lock);
	if(internal){
		if(scm->tzmem_pool)r=EBUSY;
		else scm->tzmem_pool=pool;
	}else if(scm->tzmem_external_pools==UINT_MAX)r=EOVERFLOW;
	else scm->tzmem_external_pools++;
	spinlock_unlock_irqrestore(&scm->tzmem_lock,flags);
	return r;
}

void qcom_tzmem_state_unregister(qcom_scm_state*scm,qcom_tzmem_pool*pool,bool internal){
	uintn_t flags;
	if(unlikely(!scm||!pool))return;
	flags=spinlock_lock_irqsave(&scm->tzmem_lock);
	if(internal){
		if(scm->tzmem_pool==pool)scm->tzmem_pool=NULL;
		else WARN_ON(true);
	}else if(scm->tzmem_external_pools)scm->tzmem_external_pools--;
	else WARN_ON(true);
	spinlock_unlock_irqrestore(&scm->tzmem_lock,flags);
}

unsigned qcom_tzmem_state_external_count(qcom_scm_state*scm){
	unsigned count;
	uintn_t flags;
	if(unlikely(!scm))return 0;
	flags=spinlock_lock_irqsave(&scm->tzmem_lock);
	count=scm->tzmem_external_pools;
	spinlock_unlock_irqrestore(&scm->tzmem_lock,flags);
	return count;
}

int qcom_scm_ext_args_acquire(device*dev,void**cpu,dma_addr_t*dma){
	qcom_scm_state*scm;
	uintn_t state_flags,slot_flags;
	unsigned index;
	if(unlikely(!dev||!cpu||!dma))return EINVAL;
	*cpu=NULL;
	*dma=UINT64_MAX;
	state_flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	scm=qcom_scm_active;
	if(!scm||scm->dev!=dev||!scm->ext_pool){
		spinlock_unlock_irqrestore(&qcom_scm_state_lock,state_flags);
		return ENODEV;
	}
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,state_flags);
	slot_flags=spinlock_lock_irqsave(&scm->ext_lock);
	for(index=0;index<QCOM_SCM_EXT_SLOT_COUNT;index++)if(!(scm->ext_slots&BIT(index)))break;
	if(index==QCOM_SCM_EXT_SLOT_COUNT){
		spinlock_unlock_irqrestore(&scm->ext_lock,slot_flags);
		return EBUSY;
	}
	scm->ext_slots|=BIT(index);
	*cpu=(uint8_t*)scm->ext_pool+index*QCOM_SCM_EXT_SLOT_SIZE;
	*dma=scm->ext_pool_dma+index*QCOM_SCM_EXT_SLOT_SIZE;
	memzero(*cpu,QCOM_SCM_EXT_SLOT_SIZE);
	mem_barrier();
	spinlock_unlock_irqrestore(&scm->ext_lock,slot_flags);
	return 0;
}

void qcom_scm_ext_args_release(device*dev,void*cpu,dma_addr_t dma){
	qcom_scm_state*scm;
	uintptr_t offset;
	uintn_t state_flags,slot_flags;
	unsigned index;
	if(unlikely(!dev||!cpu))return;
	state_flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	scm=qcom_scm_active;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,state_flags);
	if(unlikely(!scm||scm->dev!=dev||!scm->ext_pool)){
		WARN_ON(true);
		return;
	}
	if(unlikely((uintptr_t)cpu<(uintptr_t)scm->ext_pool)){
		WARN_ON(true);
		return;
	}
	offset=(uintptr_t)cpu-(uintptr_t)scm->ext_pool;
	if(unlikely(offset%QCOM_SCM_EXT_SLOT_SIZE||offset>=QCOM_SCM_EXT_SLOT_COUNT*QCOM_SCM_EXT_SLOT_SIZE||dma!=scm->ext_pool_dma+offset)){
		WARN_ON(true);
		return;
	}
	index=(unsigned)(offset/QCOM_SCM_EXT_SLOT_SIZE);
	slot_flags=spinlock_lock_irqsave(&scm->ext_lock);
	if(unlikely(!(scm->ext_slots&BIT(index))))WARN_ON(true);
	else{
		memzero(cpu,QCOM_SCM_EXT_SLOT_SIZE);
		mem_barrier();
		scm->ext_slots&=~BIT(index);
	}
	spinlock_unlock_irqrestore(&scm->ext_lock,slot_flags);
}

bool qcom_scm_is_available(void){
	return qcom_scm_state_get(true)!=NULL;
}

qcom_scm_convention qcom_scm_get_convention(void){
	qcom_scm_convention convention=QCOM_SCM_CONVENTION_UNKNOWN;
	uintn_t flags=spinlock_lock_irqsave(&qcom_scm_state_lock);
	if(qcom_scm_active)convention=qcom_scm_active->convention;
	spinlock_unlock_irqrestore(&qcom_scm_state_lock,flags);
	return convention;
}

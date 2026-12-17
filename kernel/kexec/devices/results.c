/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "device-handoff"
#include"device-handoff-private.h"
#include<kernel/core/spinlock.h>

/* What each participant did at its stop; read once the stops are done. */
static spinlock results_lock=spinlock_initiator;
static device_handoff_result results[DEVICE_HANDOFF_RESULT_MAX];
static size_t result_count;
static size_t result_dropped;

void device_handoff_report(const char*name,bool attempted,int rc){
	/* NUL padded to the full field: every byte of it reaches the next OS. */
	char key[DEVICE_HANDOFF_RESULT_NAME]={0};
	size_t index;
	if(!name||!name[0])return;
	memcpy(key,name,strnlen(name,sizeof(key)-1U));
	uintn_t flags=spinlock_lock_irqsave(&results_lock);
	for(index=0;index<result_count;index++)if(!strcmp(results[index].name,key))break;
	if(index==result_count){
		if(result_count==ARRAY_SIZE(results)){
			result_dropped++;
			spinlock_unlock_irqrestore(&results_lock,flags);
			return;
		}
		result_count++;
	}
	memcpy(results[index].name,key,sizeof(key));
	results[index].attempted=attempted;
	results[index].truncated=name[strnlen(name,sizeof(key)-1U)]!=0;
	results[index].rc=rc;
	spinlock_unlock_irqrestore(&results_lock,flags);
}

size_t device_handoff_results(device_handoff_result*out,size_t max){
	size_t count;
	uintn_t flags=spinlock_lock_irqsave(&results_lock);
	count=out?MIN(max,result_count):0;
	for(size_t i=0;i<count;i++)out[i]=results[i];
	spinlock_unlock_irqrestore(&results_lock,flags);
	return count;
}

size_t device_handoff_results_dropped(void){
	size_t dropped;
	uintn_t flags=spinlock_lock_irqsave(&results_lock);
	dropped=result_dropped;
	spinlock_unlock_irqrestore(&results_lock,flags);
	return dropped;
}

void device_handoff_results_clear(void){
	uintn_t flags=spinlock_lock_irqsave(&results_lock);
	memset(results,0,sizeof(results));
	result_count=0;
	result_dropped=0;
	spinlock_unlock_irqrestore(&results_lock,flags);
}

/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vma-private.h"

int mm_notifier_register_locked(mm_struct*mm,mm_notifier*subscription){
	if(!mm||!subscription||!subscription->ops||!subscription->ops->start||subscription->start>=subscription->end)return EINVAL;
	if(subscription->mm)return EALREADY;
	if(!mm_object_get(mm))return ESRCH;
	subscription->mm=mm;
	subscription->active_sequence=0;
	subscription->next=mm->notifiers;
	mm->notifiers=subscription;
	return 0;
}

int mm_notifier_register(mm_struct*mm,mm_notifier*subscription){
	if(!mm)return EINVAL;
	spinlock_lock(&mm->lock);
	int result=mm_notifier_register_locked(mm,subscription);
	spinlock_unlock(&mm->lock);
	return result;
}

void mm_notifier_unregister(mm_notifier*subscription){
	if(!subscription||!subscription->mm)return;
	mm_struct*mm=subscription->mm;
	spinlock_lock(&mm->lock);
	mm_notifier**link=&mm->notifiers;
	while(*link&&*link!=subscription)link=&(*link)->next;
	if(*link)*link=subscription->next;
	subscription->mm=NULL;
	subscription->next=NULL;
	spinlock_unlock(&mm->lock);
	mm_object_put(mm);
}

void mm_notify_end_locked(mm_invalidation*range){
	if(!range||!range->active)return;
	mm_struct*mm=range->mm;
	for(mm_notifier*sub=mm->notifiers;sub;sub=sub->next){
		if(sub->active_sequence!=range->sequence)continue;
		if(sub->ops->end)sub->ops->end(sub,range);
		sub->active_sequence=0;
	}
	range->active=false;
}

int mm_notify_begin_locked(mm_struct*mm,mm_invalidation*range,uintn_t start,uintn_t end,mm_invalidation_event event){
	*range=(mm_invalidation){.mm=mm,.start=start,.end=end,.event=event};
	if(!mm->notifiers||start>=end)return 0;
	if(!++mm->notifier_sequence)mm->notifier_sequence++;
	range->sequence=mm->notifier_sequence;
	range->active=true;
	int error=0;
	for(mm_notifier*sub=mm->notifiers;sub;sub=sub->next){
		if(event!=MM_INVALIDATE_RELEASE&&(sub->start>=end||sub->end<=start))continue;
		int result=sub->ops->start(sub,range);
		if(!result)sub->active_sequence=range->sequence;
		else if(!error)error=result;
	}
	if(error&&event!=MM_INVALIDATE_RELEASE)mm_notify_end_locked(range);
	return error;
}

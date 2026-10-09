/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"controller-transaction.h"
#include<limits.h>

static efi_controller_transaction*find_controller(efi_domain*domain,uintn_t controller){
	for(list*l=list_first(domain->controller_transactions);l;l=list_next(l)){
		container_val(transaction,l,efi_controller_transaction,node);
		if(transaction->controller==controller)return transaction;
	}
	return NULL;
}

static bool wait_cycle(efi_domain*domain,uintn_t actor,uintn_t owner){
	size_t limit=1;
	for(list*l=list_first(domain->controller_waiters);l;l=list_next(l))limit++;
	for(size_t depth=0;depth<limit;depth++){
		if(actor==owner)return true;
		uintn_t next=0;
		for(list*l=list_first(domain->controller_waiters);l;l=list_next(l)){
			container_val(waiter,l,efi_controller_transaction,wait_node);
			if(waiter->actor==owner){
				next=waiter->waiting_for;
				break;
			}
		}
		if(!next)return false;
		owner=next;
	}
	return true;
}

efi_status efi_controller_transaction_acquire(efi_domain*domain,efi_controller_transaction*transaction,uintn_t actor,uintn_t controller){
	if(!domain||!transaction||!actor||!controller||transaction->acquired)return EFI_INVALID_PARAMETER;
	transaction->controller=controller;
	transaction->actor=actor;
	efi_status status=EFI_SUCCESS;
	spinlock_lock(&domain->controller_lock);
	for(;;){
		if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
			status=EFI_ABORTED;
			break;
		}
		efi_controller_transaction*owner=find_controller(domain,controller);
		if(!owner){
			transaction->users=1;
			list_obj_add(&domain->controller_transactions,&transaction->node);
			transaction->acquired=true;
			break;
		}
		if(owner->actor==actor){
			if(owner->users==UINT_MAX){
				status=EFI_OUT_OF_RESOURCES;
				break;
			}
			owner->users++;
			transaction->acquired=true;
			break;
		}
		if(wait_cycle(domain,actor,owner->actor)){
			status=EFI_ACCESS_DENIED;
			break;
		}
		transaction->waiting_for=owner->actor;
		list_obj_add(&domain->controller_waiters,&transaction->wait_node);
		int r=wait_queue_wait_guarded(&domain->controller_wait,&domain->controller_lock);
		list_obj_strip(&domain->controller_waiters,&transaction->wait_node);
		transaction->waiting_for=0;
		if(r){
			status=EFI_ABORTED;
			break;
		}
	}
	spinlock_unlock(&domain->controller_lock);
	return status;
}

void efi_controller_transaction_release(efi_domain*domain,efi_controller_transaction*transaction){
	if(!domain||!transaction||!transaction->acquired)return;
	spinlock_lock(&domain->controller_lock);
	efi_controller_transaction*owner=find_controller(domain,transaction->controller);
	if(owner&&owner->actor==transaction->actor&&!--owner->users)list_obj_strip(&domain->controller_transactions,&owner->node);
	transaction->acquired=false;
	spinlock_unlock(&domain->controller_lock);
	wait_queue_wake_all(&domain->controller_wait);
}

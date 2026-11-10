/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-controller-concurrent-test"
#include"../../uefi/domain/controller-transaction.h"
#include"../../uefi/domain/event-private.h"
#include"../../uefi/execution/execution-private.h"
#include"../../../utils/efi-fixtures/binding-concurrent.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/task/signal.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void transaction_tests(void){
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	efi_controller_transaction first={0},nested={0},other={0},cycle={0},waiter={0};
	uintn_t actor=(uintn_t)&first,rival=(uintn_t)&other;
	check(domain!=NULL,"create a Runtime for controller transaction regressions");
	if(!domain)return;
	check(!efi_controller_transaction_acquire(domain,&first,actor,1),"reserve a controller for an execution actor");
	check(efi_domain_destroy(domain)==EBUSY,"controller reservations prevent Runtime destruction");
	check(!efi_controller_transaction_acquire(domain,&nested,actor,1)&&first.users==2,"nested callbacks can reenter their controller transaction");
	efi_controller_transaction_release(domain,&nested);
	check(first.users==1&&domain->controller_transactions,"nested release retains the outer reservation");
	check(!efi_controller_transaction_acquire(domain,&other,rival,2),"a different controller can be reserved independently");
	waiter.actor=rival;
	waiter.waiting_for=actor;
	spinlock_lock(&domain->controller_lock);
	list_obj_add(&domain->controller_waiters,&waiter.wait_node);
	spinlock_unlock(&domain->controller_lock);
	check(efi_controller_transaction_acquire(domain,&cycle,actor,2)==EFI_ACCESS_DENIED,"cross-controller wait cycles fail before sleeping");
	spinlock_lock(&domain->controller_lock);
	list_obj_strip(&domain->controller_waiters,&waiter.wait_node);
	spinlock_unlock(&domain->controller_lock);
	efi_controller_transaction_release(domain,&other);
	efi_controller_transaction_release(domain,&first);
	check(!domain->controller_transactions&&!domain->controller_waiters,"final release removes all reservation and wait state");
	efi_domain_begin_abort(domain);
	check(efi_controller_transaction_acquire(domain,&cycle,actor,1)==EFI_ABORTED,"a dying Runtime rejects new transactions");
	check(!efi_domain_destroy(domain),"transaction cleanup permits Runtime teardown");
	efi_domain_unref(domain);
}

static bool read_contract(efi_domain*domain,uintn_t address,binding_concurrent_contract*contract){
	uintn_t base=mm_pinned_phys(domain->memory);
	size_t size=mm_pinned_size(domain->memory);
	if(address<base||address-base>size||sizeof(*contract)>size-(address-base))return false;
	const binding_concurrent_contract*shared=(void*)mm_phys_to_virt(address);
	(void)__atomic_load_n(&shared->supported_entered,__ATOMIC_ACQUIRE);
	(void)__atomic_load_n(&shared->holder_status,__ATOMIC_ACQUIRE);
	return !mm_copy_from_user(domain->mm,contract,address,sizeof(*contract))&&contract->signature==EFI_BINDING_FIXTURE_SIGNATURE;
}

static bool wait_holder_return(efi_domain*domain,uintn_t address,binding_concurrent_contract*contract){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when read_contract(domain,address,contract)&&contract->holder_status!=EFI_NOT_READY",__FILE__,__LINE__);
		do{
			if(read_contract(domain,address,contract)&&contract->holder_status!=EFI_NOT_READY)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool wait_holder(efi_domain*domain,uintn_t*address,binding_concurrent_contract*contract){
	static const efi_guid marker=EFI_BINDING_CONCURRENT_PROTOCOL_GUID;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !efi_protocol_first(domain,&marker,address)&&read_contract(domain,*address,contract)&&contract->supported_entered",__FILE__,__LINE__);
		do{
			if(!efi_protocol_first(domain,&marker,address)&&read_contract(domain,*address,contract)&&contract->supported_entered)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool wait_peer(efi_domain*domain){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when waiting",__FILE__,__LINE__);
		do{
			spinlock_lock(&domain->controller_lock);
			bool waiting=domain->controller_waiters!=NULL;
			spinlock_unlock(&domain->controller_lock);
			if(waiting)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static void concurrent_native(void){
	efi_domain*domain=efi_domain_default_get();
	binding_concurrent_contract*contract=malloc(sizeof(*contract));
	task*holder=NULL,*peer=NULL,*holder_pin=NULL,*peer_pin=NULL;
	efi_domain_info before={0},after={0};
	uintn_t address=0,gate=0,finish=0;
	bool holder_started=false,peer_started=false;
	check(domain&&contract,"prepare concurrent guest controller execution");
	if(!domain||!contract)goto done;
	check(!efi_execution_tables_create(domain),"populate service tables before measuring concurrent Runtime ownership");
	efi_domain_query(domain,&before);
	holder=user_task_create("efi-binding-holder","/efi/binding-holder.efi");
	check(holder!=NULL,"create the reservation-holding EFI task");
	if(!holder)goto done;
	holder_pin=task_get(holder);
	holder_started=task_start(holder)==0;
	check(holder_started,"start the reservation-holding EFI task");
	if(!holder_started)goto done;
	check(wait_holder(domain,&address,contract),"driver Supported enters its gated guest continuation");
	if(!address||!contract->supported_entered)goto done;
	gate=(uintn_t)contract->gate;
	finish=(uintn_t)contract->finish;
	peer=user_task_create("efi-binding-peer","/efi/binding-peer.efi");
	check(peer&&peer!=holder,"create a distinct competing EFI task");
	if(!peer)goto done;
	peer_pin=task_get(peer);
	peer_started=task_start(peer)==0;
	check(peer_started,"start the competing EFI controller transaction");
	if(!peer_started)goto done;
	check(wait_peer(domain),"competing ConnectController is on the guarded transaction wait queue");
	check(
		read_contract(domain,address,contract)&&contract->support_calls==1&&!contract->peer_finished,
		"the competing task cannot execute Supported while the first transaction is suspended"
	);
	check(!efi_event_signal(domain,gate),"release the suspended Supported callback");
	int code=-1;
	check(!task_join(peer,&code)&&!code&&peer_pin->image_status_valid&&peer_pin->image_status==EFI_SUCCESS,"the competing task resumes after commit");
	peer_started=false;
	peer=NULL;
	/* Releasing the kernel reservation can wake the peer before the holder
	 * publishes its userspace return value. Join only orders the peer's writes. */
	check(wait_holder_return(domain,address,contract),"the holder publishes its completed ConnectController return");
	check(
		read_contract(domain,address,contract)&&contract->support_calls==2&&contract->peer_finished&&
		contract->holder_status==EFI_SUCCESS&&contract->peer_status==EFI_NOT_FOUND,
		"serialized transactions preserve one owner and deterministic peer status"
	);
	check(!efi_event_signal(domain,finish),"release the holder's teardown continuation");
	check(!task_join(holder,&code)&&!code&&holder_pin->image_status_valid&&holder_pin->image_status==EFI_SUCCESS,"holder tears down its driver and controller");
	holder_started=false;
	holder=NULL;
	spinlock_lock(&domain->controller_lock);
	bool empty=!domain->controller_transactions&&!domain->controller_waiters;
	spinlock_unlock(&domain->controller_lock);
	check(empty,"guest completion leaves no transaction reservations");
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after),
		"concurrent calls return all image, stack, event, handle and Pool pages"
	);
done:
	if(holder_started||peer_started){
		efi_domain_terminate(domain);
		if(peer_started)task_join(peer,NULL);
		if(holder_started)task_join(holder,NULL);
	}
	if(holder&&!holder_started)task_free(holder);
	if(peer&&!peer_started)task_free(peer);
	if(holder_pin)task_put(holder_pin);
	if(peer_pin)task_put(peer_pin);
	free(contract);
	if(domain)efi_domain_unref(domain);
}

static int efi_controller_concurrent_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/binding-holder.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	transaction_tests();
	concurrent_native();
	log_info("EFI controller concurrent self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_controller_concurrent,"efi-controller-concurrent","EFI controller concurrency self test",
	efi_controller_concurrent_selftest,SELFTEST_ALLOW_ENODEV
);

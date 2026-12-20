/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-callback-test"
#include"../../uefi/domain/event-private.h"
#include"../../uefi/execution/boot-exit-private.h"
#include<kernel/core/log.h>
#include<kernel/task/exec.h>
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

static void backend_tests(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_event_notification notification={0};
	uintn_t first=0,second=0,high=0,wait=0,plain=0,grouped=0;
	uintn_t owner=(uintn_t)&first,foreign=(uintn_t)&second;
	uintn_t function=(uintn_t)&backend_tests;
	efi_domain_info before={0},after={0};
	static const efi_guid group={0x125d2feb,0x40c1,0x4481,{0x8f,0x7a,0x44,0x9d,0xbb,0xe2,0x59,0x32}};
	check(domain!=NULL,"create a domain for callback queue regressions");
	if(!domain)return;
	efi_domain_query(domain,&before);
	size_t initial_used=efi_domain_info_used_pages(&before);
	check(!efi_event_create(domain,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,function,owner,&first),"create a callback notification");
	check(!efi_event_create(domain,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,function,foreign,&second),"create a second notification");
	check(!efi_event_create(domain,EVT_NOTIFY_SIGNAL,TPL_NOTIFY,function,0,&high),"create a higher-TPL notification");
	if(!first||!second||!high)goto done;
	efi_event_creator(domain,first,owner);
	efi_event_creator(domain,second,owner);
	efi_event_creator(domain,high,owner);
	efi_event_tpl_change(domain,0,TPL_HIGH_LEVEL);
	check(!efi_event_signal(domain,second)&&!efi_event_signal(domain,first)&&!efi_event_signal(domain,second),"queue FIFO and coalesced signals");
	check(!efi_event_signal(domain,high),"queue a higher-priority notification");
	check(!efi_event_take(domain,owner,&notification),"another member's high TPL masks notification dispatch");
	efi_event_tpl_change(domain,TPL_HIGH_LEVEL,TPL_APPLICATION);
	check(efi_event_take(domain,owner,&notification)&&notification.handle==high&&notification.tpl==TPL_NOTIFY,"highest TPL is dispatched first");
	if(notification.event){
		check(efi_domain_destroy(domain)==EBUSY,"a pinned callback prevents domain destruction");
		check(!efi_event_take(domain,foreign,&(efi_event_notification){0}),"dispatch ownership prevents concurrent foreign callbacks");
		efi_event_complete(domain,notification.event);
		notification.event=NULL;
	}
	check(efi_event_take(domain,owner,&notification)&&notification.handle==second,"same-TPL notifications retain FIFO order");
	if(notification.event)efi_event_complete(domain,notification.event),notification.event=NULL;
	check(efi_event_take(domain,owner,&notification)&&notification.handle==first&&notification.context==owner,"callback transports its event and context");
	if(notification.event){
		check(!efi_event_signal(domain,first),"a running callback can queue its next notification");
		check(!efi_event_take(domain,owner,&(efi_event_notification){0}),"a notification cannot invoke its running callback twice");
		efi_event_complete(domain,notification.event);
		notification.event=NULL;
	}
	check(efi_event_take(domain,owner,&notification)&&notification.handle==first,"re-signaling runs after callback completion");
	if(notification.event){
		efi_domain_query(domain,&before);
		check(!efi_event_close(domain,first),"a callback can close its own event");
		check(efi_event_validate(domain,first)==EFI_INVALID_PARAMETER,"closing immediately removes the handle from the registry");
		check(
			!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
			"running callback pins closed event backing"
		);
		efi_event_complete(domain,notification.event);
		notification.event=NULL;
		check(
			!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)+1==efi_domain_info_used_pages(&before),
			"callback completion releases closed backing exactly once"
		);
		first=0;
	}
	check(!efi_event_take(domain,owner,&notification),"coalescing and callback close leave no stale work");
	efi_event_dispatch_idle(domain,owner);
	efi_event_creator(domain,second,foreign);
	check(!efi_event_signal(domain,second),"signal an event owned by another execution");
	check(!efi_event_take(domain,owner,&notification),"callbacks stay on the creator's execution");
	check(efi_event_take(domain,foreign,&notification)&&notification.handle==second,"the creator can dispatch its pending callback");
	if(notification.event)efi_event_complete(domain,notification.event),notification.event=NULL;
	efi_event_dispatch_idle(domain,foreign);
	check(!efi_event_create(domain,EVT_NOTIFY_WAIT,TPL_CALLBACK,function,0,&wait),"create a wait notification");
	efi_event_creator(domain,wait,owner);
	efi_event_wait_cursor cursor={.index=SIZE_MAX};
	check(
		efi_event_check_call(domain,wait,owner,&cursor)==EFI_NOT_READY&&cursor.notified==wait&&efi_event_check_pending(domain,&cursor),
		"CheckEvent keeps a continuation until its WAIT notification completes"
	);
	check(efi_event_take(domain,owner,&notification)&&notification.handle==wait,"dispatch the queued WAIT notification");
	if(notification.event){
		check(!efi_event_signal(domain,wait),"WAIT callback can signal the event being checked");
		efi_event_complete(domain,notification.event);
		notification.event=NULL;
	}
	check(!efi_event_check_pending(domain,&cursor)&&!efi_event_check_finish(domain,wait),"CheckEvent rechecks and consumes a callback-produced signal");
	check(efi_event_check(domain,high)==EFI_INVALID_PARAMETER,"CheckEvent rejects SIGNAL notifications");
	size_t index=SIZE_MAX;
	check(efi_event_wait(domain,&high,1,&index)==EFI_INVALID_PARAMETER&&index==0,"WaitForEvent reports the invalid SIGNAL event index");
	efi_event_dispatch_idle(domain,owner);
	check(!efi_event_create_ex(domain,0,0,0,0,&group,&plain),"create a plain member of an event group");
	check(!efi_event_create_ex(domain,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,function,0,&group,&grouped),"create a notifying group member");
	check(!efi_event_signal(domain,grouped)&&!efi_event_check(domain,plain),"group state is installed before notification execution");
	check(efi_event_take(domain,owner,&notification)&&notification.handle==grouped,"group signaling queues notification members");
	if(notification.event)efi_event_complete(domain,notification.event),notification.event=NULL;
	efi_event_dispatch_idle(domain,owner);
	check(!efi_event_signal(domain,high)&&!efi_event_close(domain,high),"close cancels a queued notification");
	high=0;
	check(!efi_event_take(domain,owner,&notification),"closed queued work is not dispatched");
	efi_event_dispatch_idle(domain,owner);
	efi_events_remove_owner(domain,foreign);
	check(efi_event_validate(domain,second)==EFI_INVALID_PARAMETER,"creator teardown removes its event handles");
	second=0;
done:
	if(notification.event)efi_event_complete(domain,notification.event);
	efi_event_dispatch_idle(domain,owner);
	efi_event_dispatch_idle(domain,foreign);
	if(first)efi_event_close(domain,first);
	if(second)efi_event_close(domain,second);
	if(high)efi_event_close(domain,high);
	if(wait)efi_event_close(domain,wait);
	if(plain)efi_event_close(domain,plain);
	if(grouped)efi_event_close(domain,grouped);
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==initial_used,
		"callback queue cleanup restores every event backing page"
	);
	check(efi_domain_destroy(domain)==0,"destroy the drained callback domain");
	efi_domain_unref(domain);
}

static void exit_order_tests(void){
	enum exit_test_event{EXIT_TEST_FIRST,EXIT_TEST_SECOND,EXIT_TEST_HIGH,EXIT_TEST_COUNT};
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	if(!domain){
		check(false,"create a domain for exit-notification priority checks");
		return;
	}
	const efi_tpl priorities[EXIT_TEST_COUNT]={TPL_CALLBACK,TPL_CALLBACK,TPL_NOTIFY};
	uintn_t events[ARRAY_SIZE(priorities)]={0};
	uintn_t owner=(uintn_t)&events,foreign=(uintn_t)&domain;
	efi_event_notification current={0},nested={0};
	efi_tpl active=0;
	bool frozen=false;
	for(unsigned i=0;i<ARRAY_SIZE(events);i++){
		efi_status status=efi_event_create_ex(
			domain,EVT_NOTIFY_SIGNAL,priorities[i],(uintn_t)exit_order_tests,0,&gEfiEventExitBootServicesGuid,&events[i]
		);
		if(status!=EFI_SUCCESS){
			check(false,"create exit notifications with distinct priorities");
			goto done;
		}
		efi_event_creator(domain,events[i],foreign);
	}
	spinlock_lock(&domain->event_lock);
	domain->boot_exit_owner=owner;
	spinlock_unlock(&domain->event_lock);
	efi_event_tpl_change(domain,0,TPL_HIGH_LEVEL);
	frozen=true;
	efi_events_signal_group(domain,&gEfiEventExitBootServicesGuid);
	check(
		efi_event_take(domain,owner,&current)&&current.handle==events[EXIT_TEST_HIGH],
		"exit owner dispatches the highest notification despite a frozen foreign TPL"
	);
	if(!current.event)goto done;
	efi_event_tpl_change(domain,0,TPL_NOTIFY);
	active=TPL_NOTIFY;
	bool taken=efi_event_take(domain,owner,&nested);
	check(!taken,"running exit notifications do not nest lower-priority callbacks");
	if(nested.event)efi_event_complete(domain,nested.event),nested.event=NULL;
	efi_event_complete(domain,current.event);
	current.event=NULL;
	efi_event_tpl_change(domain,active,0);
	active=0;
	check(efi_event_take(domain,owner,&current)&&current.tpl==TPL_CALLBACK,"the next exit notification starts after the previous one completes");
	if(!current.event)goto done;
	efi_event_tpl_change(domain,0,TPL_CALLBACK);
	active=TPL_CALLBACK;
	taken=efi_event_take(domain,owner,&nested);
	check(!taken,"exit ownership does not permit same-TPL reentrancy");
	if(nested.event)efi_event_complete(domain,nested.event),nested.event=NULL;
	efi_event_tpl_change(domain,TPL_HIGH_LEVEL,0);
	frozen=false;
	check(!efi_event_signal(domain,events[EXIT_TEST_HIGH]),"queue a higher-priority notification during an exit callback");
	check(efi_event_take(domain,owner,&nested)&&nested.tpl==TPL_NOTIFY,"higher-TPL notifications may still nest normally");
	if(nested.event)efi_event_complete(domain,nested.event),nested.event=NULL;
done:
	if(nested.event)efi_event_complete(domain,nested.event);
	if(current.event)efi_event_complete(domain,current.event);
	if(active)efi_event_tpl_change(domain,active,0);
	if(frozen)efi_event_tpl_change(domain,TPL_HIGH_LEVEL,0);
	spinlock_lock(&domain->event_lock);
	domain->boot_exit_owner=0;
	spinlock_unlock(&domain->event_lock);
	efi_event_dispatch_idle(domain,owner);
	for(unsigned i=0;i<ARRAY_SIZE(events);i++)if(events[i])efi_event_close(domain,events[i]);
	check(!efi_domain_destroy(domain),"release all exit notifications and dispatch ownership");
	efi_domain_unref(domain);
}

static void before_exit_group_tests(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	uintn_t before=0,exit=0,owner=(uintn_t)&before,foreign=(uintn_t)&domain;
	efi_event_notification notification={0};
	check(domain!=NULL,"create a domain for ordered ExitBootServices groups");
	if(!domain)return;
	check(
		!efi_event_create_ex(domain,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,(uintn_t)before_exit_group_tests,0,
			&gEfiEventBeforeExitBootServicesGuid,&before)&&
		!efi_event_create_ex(domain,EVT_NOTIFY_SIGNAL,TPL_CALLBACK,(uintn_t)before_exit_group_tests,0,
			&gEfiEventExitBootServicesGuid,&exit),
		"create BeforeExitBootServices and ExitBootServices callbacks");
	if(!before||!exit)goto done;
	efi_event_creator(domain,before,foreign);
	efi_event_creator(domain,exit,foreign);
	spinlock_lock(&domain->event_lock);
	domain->boot_exit_owner=owner;
	spinlock_unlock(&domain->event_lock);
	efi_boot_exit_signal_notifications(domain);
	efi_boot_exit_signal_notifications(domain);
	check(domain->boot_exit_notifications_sent&&!domain->boot_exit_exit_notifications_sent,
		"signal the BeforeExitBootServices group once");
	check(efi_event_take(domain,owner,&notification)&&notification.handle==before,
		"BeforeExitBootServices callbacks run before ExitBootServices callbacks");
	if(notification.event)efi_event_complete(domain,notification.event),notification.event=NULL;
	efi_boot_exit_signal_exit_notifications(domain);
	check(domain->boot_exit_notifications_sent&&domain->boot_exit_exit_notifications_sent,
		"signal the ordered ExitBootServices groups once");
	check(efi_event_take(domain,owner,&notification)&&notification.handle==exit,
		"ExitBootServices callbacks run after the before-exit group completes");
	if(notification.event)efi_event_complete(domain,notification.event),notification.event=NULL;
done:
	if(notification.event)efi_event_complete(domain,notification.event);
	spinlock_lock(&domain->event_lock);
	domain->boot_exit_owner=0;
	spinlock_unlock(&domain->event_lock);
	if(before)efi_event_close(domain,before);
	if(exit)efi_event_close(domain,exit);
	check(!efi_domain_destroy(domain),"release ordered ExitBootServices callbacks");
	efi_domain_unref(domain);
}

static void exit_release_state_tests(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_execution*image=NULL;
	efi_boot_exit*exit=NULL;
	check(domain!=NULL,"create a domain for ExitBootServices release state");
	if(!domain)return;
	image=calloc(1,sizeof(*image));
	exit=calloc(1,sizeof(*exit));
	check(image&&exit,"allocate handoff state for the ExitBootServices owner");
	if(!image||!exit){free(image);free(exit);image=NULL;goto done;}
	image->domain=domain;
	image->boot_exit=exit;
	spinlock_lock(&domain->event_lock);
	domain->boot_exit_owner=(uintn_t)image;
	domain->boot_exit_notifications_sent=true;
	domain->boot_exit_exit_notifications_sent=true;
	spinlock_unlock(&domain->event_lock);
	check(efi_domain_runtime_phase_enter(domain,EFI_DOMAIN_BOOT_SERVICES,EFI_DOMAIN_EXITING),
		"enter EXITING before releasing the owning image");
	efi_boot_exit_release(image);
	spinlock_lock(&domain->event_lock);
	check(domain->boot_exit_owner==0&&domain->boot_exit_notifications_sent&&
		!domain->boot_exit_exit_notifications_sent,
		"release clears only the owning image's Exit notification flag");
	spinlock_unlock(&domain->event_lock);
done:
	if(image&&image->boot_exit)efi_boot_exit_release(image);
	free(image);
	check(!efi_domain_destroy(domain),"release the ExitBootServices owner domain");
	efi_domain_unref(domain);
}

static void exit_release_foreign_state_tests(void){
	efi_domain*domain=efi_domain_create(6,EFI_EXECUTION_EL0);
	efi_execution*image=NULL;
	efi_boot_exit*exit=NULL;
	uintn_t owner=(uintn_t)&domain;
	check(domain!=NULL,"create a domain for foreign ExitBootServices release state");
	if(!domain)return;
	image=calloc(1,sizeof(*image));
	exit=calloc(1,sizeof(*exit));
	check(image&&exit,"allocate handoff state for a non-owning image");
	if(!image||!exit){free(image);free(exit);image=NULL;goto done;}
	image->domain=domain;
	image->boot_exit=exit;
	spinlock_lock(&domain->event_lock);
	domain->boot_exit_owner=owner;
	domain->boot_exit_notifications_sent=true;
	domain->boot_exit_exit_notifications_sent=true;
	spinlock_unlock(&domain->event_lock);
	check(efi_domain_runtime_phase_enter(domain,EFI_DOMAIN_BOOT_SERVICES,EFI_DOMAIN_EXITING),
		"enter EXITING before releasing a non-owning image");
	efi_boot_exit_release(image);
	spinlock_lock(&domain->event_lock);
	check(domain->boot_exit_owner==owner&&domain->boot_exit_notifications_sent&&
		domain->boot_exit_exit_notifications_sent,
		"a non-owner release preserves ExitBootServices state");
	domain->boot_exit_owner=0;
	spinlock_unlock(&domain->event_lock);
done:
	if(image&&image->boot_exit)efi_boot_exit_release(image);
	free(image);
	spinlock_lock(&domain->event_lock);
	domain->boot_exit_owner=0;
	spinlock_unlock(&domain->event_lock);
	check(!efi_domain_destroy(domain),"release the non-owner ExitBootServices domain");
	efi_domain_unref(domain);
}

static bool execute(const char*path,int expected_code,bool success){
	task*child=user_task_create("efi-callback-test",path);
	check(child!=NULL,"create a native EFI callback regression fixture");
	if(!child)return false;
	task*pin=task_get(child);
	int code=-1;
	bool result=false;
	if(task_start(child)){
		check(false,"start the native callback fixture");
		task_free(child);
	}else{
		result=!task_join(child,&code)&&code==expected_code;
		if(success)result=result&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS;
		check(result,"native callback execution produces the expected result");
	}
	task_put(pin);
	return result;
}

static void fault_tests(void){
	efi_domain*domain=efi_domain_default_get(),*replacement=NULL;
	efi_domain_info before={0},after={0};
	task*held=NULL;
	check(domain!=NULL,"retain the callback fault's domain");
	if(!domain)return;
	efi_domain_query(domain,&before);
	held=user_task_create("efi-callback-held","/efi/hold.efi");
	if(held&&task_start(held)){
		task_free(held);
		held=NULL;
	}
	check(held!=NULL,"start another member before a callback fault");
	if(held){
		bool attached=false;
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when attached",__FILE__,__LINE__);
			do{
				sched_lock_acquire();
				attached=held->exec_binding!=NULL;
				sched_lock_release();
				if(attached)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(attached,"the other member joined the faulting domain");
	}
	execute("/efi/callback-fault.efi",128+SIGSEGV,false);
	if(held){
		int code=-1;
		check(!task_join(held,&code)&&code==128+SIGKILL,"a callback fault terminates the other domain member");
	}
	check(!efi_domain_query(domain,&after)&&after.state==EFI_DOMAIN_DEAD,"callback faults destroy their runtime after cleanup");
	replacement=efi_domain_default_get();
	check(
		replacement&&replacement!=domain&&!efi_domain_query(replacement,&after)&&after.generation==before.generation+1,
		"the default runtime is reconstructed after a callback fault"
	);
	if(replacement)execute("/efi/HelloWorld.efi",0,true);
	efi_domain_unref(replacement);
	efi_domain_unref(domain);
}

static int efi_callback_selftest(void){
	passed=failed=0;
	backend_tests();
	exit_order_tests();
	before_exit_group_tests();
	exit_release_state_tests();
	exit_release_foreign_state_tests();
	execute("/efi/callback.efi",0,true);
	fault_tests();
	log_info("EFI callback self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_callback,"efi-callback","EFI guest callback self test",efi_callback_selftest,SELFTEST_DEFAULT);

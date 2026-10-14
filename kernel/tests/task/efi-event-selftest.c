/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-event-test"
#include"../../uefi/domain/domain-private.h"
#include<efi/boot_services.h>
#include<kernel/core/log.h>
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

typedef struct event_worker{
	efi_domain*domain;
	uintn_t handle;
	bool ready;
	bool close;
	bool wait;
}event_worker;

static int worker_entry(void*argument){
	event_worker*worker=argument;
	__atomic_store_n(&worker->ready,true,__ATOMIC_RELEASE);
	if(worker->wait){
		size_t index=SIZE_MAX;
		return efi_event_wait(worker->domain,&worker->handle,1,&index)==EFI_SUCCESS&&index==0?0:EIO;
	}
	task_msleep(10);
	if(worker->close)return efi_event_close(worker->domain,worker->handle)==EFI_SUCCESS?0:EIO;
	return efi_event_signal(worker->domain,worker->handle)==EFI_SUCCESS?0:EIO;
}

static task*start_worker(event_worker*worker){
	task*child=task_create_kernel_ex("efi-event-worker",worker_entry,worker,TASK_PRIORITY_DEFAULT,false);
	if(!child)return NULL;
	if(task_start(child)){
		task_free(child);
		return NULL;
	}
	return child;
}

static void wait_tests(efi_domain*domain){
	uintn_t handle=0,other=0;
	size_t index=SIZE_MAX;
	int result=-1;
	check(efi_event_create(domain,0,0,0,0,&handle)==EFI_SUCCESS,"create a manual event for cross-thread waiting");
	if(!handle)return;
	event_worker worker={.domain=domain,.handle=handle};
	task*child=start_worker(&worker);
	check(child!=NULL,"start a concurrent signal producer");
	if(child){
		check(efi_event_wait(domain,&handle,1,&index)==EFI_SUCCESS&&index==0,"WaitForEvent wakes on another thread's signal");
		check(!task_join(child,&result)&&result==0,"the concurrent signal producer exits cleanly");
	}
	worker=(event_worker){.domain=domain,.handle=handle,.close=true};
	child=start_worker(&worker);
	check(child!=NULL,"start a concurrent event closer");
	if(child){
		index=SIZE_MAX;
		check(
			efi_event_wait(domain,&handle,1,&index)==EFI_INVALID_PARAMETER&&index==0,
			"closing a waited event wakes its waiter with the invalid event index"
		);
		check(!task_join(child,&result)&&result==0,"the concurrent event closer exits cleanly");
		handle=0;
	}
	if(handle)efi_event_close(domain,handle);
	check(efi_event_create(domain,0,0,0,0,&other)==EFI_SUCCESS,"create a repeated wait event");
	if(!other)return;
	/* Signal as soon as the waiter starts to exercise the registration boundary. */
	for(unsigned i=0;i<8;i++){
		worker=(event_worker){.domain=domain,.handle=other,.wait=true};
		child=start_worker(&worker);
		if(!child){
			check(false,"create a waiter at the signal registration boundary");
			break;
		}
		uint64_t deadline=timer_read_milliseconds()+1000;
		while(!__atomic_load_n(&worker.ready,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()<deadline)task_yield();
		check(efi_event_signal(domain,other)==EFI_SUCCESS,"signal at a concurrent wait registration boundary");
		check(!task_join(child,&result)&&result==0,"the signal at registration is retained or wakes the waiter");
	}
	efi_event_close(domain,other);
}

static void limit_tests(efi_domain*domain){
	uintn_t handles[EFI_EVENT_LIMIT]={0},extra=0;
	efi_domain_info before={0},after={0};
	unsigned created=0;
	efi_domain_query(domain,&before);
	for(unsigned i=0;i<ARRAY_SIZE(handles);i++){
		if(efi_event_create(domain,0,0,0,0,&handles[i])!=EFI_SUCCESS)break;
		created++;
	}
	check(created==ARRAY_SIZE(handles),"allocate the advertised event capacity");
	check(efi_event_create(domain,0,0,0,0,&extra)==EFI_OUT_OF_RESOURCES,"the event registry enforces its capacity");
	if(extra)efi_event_close(domain,extra);
	for(unsigned i=0;i<created;i++)efi_event_close(domain,handles[i]);
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"capacity failure and close restore all event pages"
	);
}

static int efi_event_selftest(void){
	efi_domain*domain=efi_domain_create(8,EFI_EXECUTION_EL0),*foreign=efi_domain_create(2,EFI_EXECUTION_EL0);
	uintn_t first=0,second=0,timer=0;
	efi_domain_info before={0},after={0};
	uintn_t handles[2];
	size_t index=SIZE_MAX;
	passed=failed=0;
	check(domain&&foreign,"create independent Runtime event registries");
	if(!domain||!foreign)goto done;
	efi_domain_query(domain,&before);
	check(efi_event_create(domain,0,0,0,0,&first)==EFI_SUCCESS,"CreateEvent accepts a plain zero-type manual event");
	check(efi_event_create(domain,0,TPL_HIGH_LEVEL+1,1,1,&second)==EFI_SUCCESS,"plain event notification fields are ignored");
	check(efi_event_create(domain,EVT_TIMER,0,0,0,&timer)==EFI_SUCCESS,"create a timer event with no callback");
	if(!first||!second||!timer)goto done;
	uintn_t invalid=0;
	check(efi_event_create(domain,EVT_NOTIFY_WAIT,TPL_CALLBACK,0,0,&invalid)==EFI_INVALID_PARAMETER,"notify events require a callback");
	check(!efi_event_create(domain,EVT_NOTIFY_WAIT,TPL_CALLBACK,1,0,&invalid),"register a notification without calling its guest address in kernel mode");
	if(invalid)efi_event_close(domain,invalid),invalid=0;
	check(
		efi_event_create(domain,EVT_NOTIFY_WAIT|EVT_NOTIFY_SIGNAL,TPL_CALLBACK,1,0,&invalid)==EFI_INVALID_PARAMETER,
		"the two notify event modes are mutually exclusive"
	);
	check(efi_event_check(domain,first)==EFI_NOT_READY,"a newly created event is unsignaled");
	check(efi_event_signal(foreign,first)==EFI_INVALID_PARAMETER,"event handles are scoped to their own Runtime");
	check(
		efi_domain_free_pool(domain,first)==EFI_INVALID_PARAMETER&&efi_domain_free_pages(domain,first,1)==EFI_NOT_FOUND,
		"standard memory services cannot release event-owned backing"
	);
	check(efi_event_signal(domain,second)==EFI_SUCCESS,"signal the second event");
	handles[0]=first,handles[1]=second;
	check(efi_event_wait(domain,handles,2,&index)==EFI_SUCCESS&&index==1,"multiple-event wait returns the first signaled index");
	check(efi_event_check(domain,second)==EFI_NOT_READY,"successful WaitForEvent consumes the signal");
	check(efi_event_signal(domain,first)==EFI_SUCCESS&&efi_event_signal(domain,second)==EFI_SUCCESS,"signal both events");
	check(efi_event_wait(domain,handles,2,&index)==EFI_SUCCESS&&index==0,"simultaneous signals preserve array ordering");
	check(efi_event_check(domain,second)==EFI_SUCCESS&&efi_event_check(domain,second)==EFI_NOT_READY,"CheckEvent consumes one coalesced signal");
	check(efi_event_set_timer(domain,first,timer_relative,1)==EFI_INVALID_PARAMETER,"SetTimer rejects plain events");
	check(efi_event_set_timer(domain,timer,timer_relative,UINT64_MAX)==EFI_INVALID_PARAMETER,"reject an overflowing timer deadline");
	check(efi_event_set_timer(domain,timer,timer_relative,10000)==EFI_SUCCESS,"set a relative timer in 100 ns units");
	check(efi_event_wait(domain,&timer,1,&index)==EFI_SUCCESS&&index==0,"WaitForEvent sleeps until its relative timer expires");
	check(efi_event_check(domain,timer)==EFI_NOT_READY,"a relative timer fires once");
	check(efi_event_set_timer(domain,timer,timer_periodic,0)==EFI_SUCCESS,"periodic zero trigger uses the timer tick");
	check(
		efi_event_wait(domain,&timer,1,&index)==EFI_SUCCESS&&efi_event_wait(domain,&timer,1,&index)==EFI_SUCCESS,
		"periodic timers continue firing after their first consumed signal"
	);
	check(
		efi_event_signal(domain,timer)==EFI_SUCCESS&&efi_event_set_timer(domain,timer,timer_cancel,0)==EFI_SUCCESS,
		"cancel an already signaled timer"
	);
	check(
		efi_event_check(domain,timer)==EFI_SUCCESS&&efi_event_check(domain,timer)==EFI_NOT_READY,
		"timer cancellation preserves an outstanding signal"
	);
	wait_tests(domain);
	check(efi_event_close(domain,first)==EFI_SUCCESS&&efi_event_close(domain,first)==EFI_INVALID_PARAMETER,"CloseEvent rejects repeated closes");
	first=0;
	efi_event_close(domain,second),second=0;
	efi_event_close(domain,timer),timer=0;
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"closed events restore the Runtime page quota"
	);
	limit_tests(domain);
	check(efi_event_create(domain,0,0,0,0,&first)==EFI_SUCCESS,"create an event before domain destruction");
	check(efi_domain_destroy(domain)==0,"destroy the Runtime with an outstanding event");
	check(efi_event_signal(domain,first)==EFI_ABORTED,"destroyed Runtimes reject event service calls");
done:
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
	log_info("EFI event self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_event,"efi-event","EFI Boot Services event self test",efi_event_selftest,SELFTEST_DEFAULT);

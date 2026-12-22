/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-block-async-test"
#include<kernel/tests/selftest.h>
#include"efi-block-selftest-private.h"
#include"../../uefi/providers/call-private.h"

typedef struct media_control_call{
	efi_domain*domain;
	efi_block_method method;
	uint64_t args[8];
	efi_status status;
	int destroy_status;
	bool destroy;
	bool abort;
	bool started;
	bool finished;
	completion*gate;
}media_control_call;

typedef struct discovery_stop_gate{
	completion entered,release;
}discovery_stop_gate;

typedef bool(*efi_block_check_fn)(bool,const char*);

static void hold_discovery_stop(void*data){
	discovery_stop_gate*gate=data;
	complete_all(&gate->entered);
	while(wait_for_completion(&gate->release))task_yield();
}

static bool wait_request_cancelled(efi_domain*domain,unsigned timeout_ms){
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	uint64_t started=timer_read_milliseconds();
	for(;;){
		bool cancelled=false;
		spinlock_lock(&state->queue_lock);
		for(list*l=list_first(state->requests);l;l=list_next(l)){
			container_val(request,l,efi_block_request,node);
			if(__atomic_load_n(&request->cancelled,__ATOMIC_ACQUIRE))cancelled=true;
		}
		spinlock_unlock(&state->queue_lock);
		if(cancelled)return true;
		if(timer_read_milliseconds()-started>=timeout_ms)return false;
		task_yield();
	}
}

static int control_worker(void*data){
	media_control_call*call=data;
	__atomic_store_n(&call->started,true,__ATOMIC_RELEASE);
	if(call->gate)while(wait_for_completion(call->gate))task_yield();
	if(call->abort)efi_domain_begin_abort(call->domain);
	else if(call->destroy)call->destroy_status=efi_domain_destroy(call->domain);
	else call->status=efi_block_test_invoke(call->domain,call->method,call->args);
	__atomic_store_n(&call->finished,true,__ATOMIC_RELEASE);
	return 0;
}

static bool wait_cancelled(efi_domain*domain){
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when cancelled",__FILE__,__LINE__);
		do{
			bool cancelled=false;
			spinlock_lock(&state->queue_lock);
			for(list*l=list_first(state->requests);l;l=list_next(l)){
				container_val(request,l,efi_block_request,node);
				if(__atomic_load_n(&request->cancelled,__ATOMIC_ACQUIRE))cancelled=true;
			}
			spinlock_unlock(&state->queue_lock);
			if(cancelled)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static uintn_t write_token(efi_domain*domain,uintn_t address,uintn_t event){
	efi_block_io2_token token={.event=(efi_event)event,.status=EFI_NOT_READY};
	efi_block_test_check(!mm_copy_to_user(domain->mm,address,&token,sizeof(token)),"initialize an identity-mapped asynchronous token");
	return address;
}

typedef struct gate_probe_call{
	gendisk*disk;
	void*buffer;
	size_t bytes;
	int status;
	bool finished;
}gate_probe_call;

static int gate_probe_worker(void*data){
	gate_probe_call*call=data;
	call->status=blk_read(
		call->disk,(sector_t)8U*(4096U/BLOCK_SECTOR_SIZE),call->buffer,call->bytes
	);
	__atomic_store_n(&call->finished,true,__ATOMIC_RELEASE);
	return 0;
}

static void gate_owner_test(efi_block_fixture*fixture,efi_domain*domain){
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	gendisk*disk=fixture?fixture->disks[BLOCK_PARENT_4096]:NULL;
	gate_probe_call call={.disk=disk,.bytes=4096U};
	task*probe=NULL;
	if(!efi_block_test_check(state&&disk,"prepare the 4096 gate owner test"))return;
	call.buffer=zalloc(call.bytes);
	if(!efi_block_test_check(call.buffer!=NULL,"allocate a discovery-style read buffer"))goto done;
	if(!efi_block_test_check(!efi_block_fixture_gate_arm_owner(fixture,BLOCK_PARENT_4096,BIO_READ,state),"arm the 4096 gate for the target Runtime"))goto done;
	probe=task_create_kernel_ex("efi-discovery-probe",gate_probe_worker,&call,TASK_PRIORITY_DEFAULT,false);
	if(!probe||task_start(probe)){
		if(probe)task_free(probe),probe=NULL;
		efi_block_test_check(false,"start a discovery-style read of the 4096 gate sector");
		goto done;
	}
	bool blocked=false,completed=false;
	selftest_wait_while(probe&&!(completed=__atomic_load_n(&call.finished,__ATOMIC_ACQUIRE))){
		if(efi_block_fixture_gate_entered(fixture,BLOCK_PARENT_4096)){
			blocked=true;
			break;
		}
		task_msleep(1);
	}
	efi_block_test_check(
		!blocked&&completed&&!call.status,
		"a discovery-style read of the 4096 gate sector bypasses the target Runtime gate"
	);
done:
	efi_block_fixture_gate_release(fixture,BLOCK_PARENT_4096);
	if(probe)(void)selftest_task_join(probe,NULL);
	free(call.buffer);
}

static void cancellation_test(efi_block_fixture*fixture,efi_domain*domain,bool reset,bool large){
	efi_media_test_interfaces interfaces;
	uintn_t scratch=0,first_event=0,second_event=0;
	task*control=NULL;
	media_control_call call={.domain=domain,.method=reset?EFI_BLOCK_RESET_EX:EFI_DISK_CANCEL};
	block_fixture_slot slot=large?BLOCK_PARENT_4096:BLOCK_PARENT_512;
	size_t size=large?300U*1024U:512U,pages=large?(size+3*PAGE_SIZE)/PAGE_SIZE:4;
	unsigned block=large?4096U:512U;
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	if(!efi_block_test_check(efi_block_test_interfaces(domain,fixture->disks[slot]->registry_id,&interfaces),"describe cancellation target"))return;
	if(!efi_block_test_check(
		!efi_domain_allocate_owned(domain,efi_bs_data,pages,VM_READ|VM_WRITE,&scratch),"allocate queued I/O buffers and tokens"
	))return;
	if(efi_event_create(domain,0,0,0,0,&first_event)||efi_event_create(domain,0,0,0,0,&second_event))goto done;
	efi_block_fixture_counters before={0},after={0};
	(void)efi_block_fixture_counts(fixture,slot,&before);
	if(!efi_block_test_check(!efi_block_fixture_gate_arm_owner(fixture,slot,BIO_READ,state),"arm an actual driver request gate"))goto done;
	uintn_t first=write_token(domain,scratch,first_event),second=write_token(domain,scratch+32,second_event);
	uint64_t args[8]={interfaces.block2,interfaces.media.media_id,8,first,size,scratch+PAGE_SIZE};
	efi_block_test_check(!efi_block_test_invoke(domain,EFI_BLOCK_READ_EX,args),"event I/O returns while the driver request is still in flight");
	if(!efi_block_test_check(efi_block_test_wait_gate(fixture,slot),"the accepted read reaches the delayed driver"))goto release;
	efi_block_test_check(efi_event_check(domain,first_event)==EFI_NOT_READY,"in-flight I/O has not prematurely signaled its token");
	efi_block_test_check(del_disk(fixture->disks[slot])==EBUSY,"in-flight pins prevent parent and partition removal");
	efi_block_test_check(
		efi_block_test_invoke(domain,EFI_BLOCK_READ_EX,args)==EFI_INVALID_PARAMETER,
		"a token cannot be submitted twice while its first request owns it"
	);
	args[0]=interfaces.disk2,args[2]=9*block,args[3]=second,args[4]=512,args[5]=scratch+2*PAGE_SIZE;
	efi_block_test_check(!efi_block_test_invoke(domain,EFI_DISK_WRITE_EX,args),"DiskIo2 shares the FIFO behind the blocked BlockIo2 request");
	call.args[0]=reset?interfaces.block2:interfaces.disk2;
	call.args[1]=reset;
	control=task_create_kernel_ex("efi-media-cancel",control_worker,&call,TASK_PRIORITY_DEFAULT,false);
	if(!control||task_start(control)){
		efi_block_test_check(false,"start a concurrent Cancel/Reset caller");
		if(control)task_free(control),control=NULL;
		goto release;
	}
	efi_block_test_check(wait_cancelled(domain),"Cancel/Reset marks running and queued requests before waiting for the driver");
	efi_block_test_check(!__atomic_load_n(&call.finished,__ATOMIC_ACQUIRE),"Cancel/Reset cannot return while buffers are still used by the driver");
release:
	efi_block_fixture_gate_release(fixture,slot);
	if(control){
		int code=-1;
		efi_block_test_check(!selftest_task_join(control,&code)&&!code&&!call.status,"Cancel/Reset returns after all matching requests complete");
		control=NULL;
		efi_block_test_check(
			efi_block_test_wait_status(domain,first,EFI_ABORTED)&&efi_block_test_wait_status(domain,second,EFI_ABORTED),
			"both in-flight and queued tokens complete with EFI_ABORTED"
		);
		efi_block_test_check(
			!efi_event_check(domain,first_event)&&!efi_event_check(domain,second_event),"each aborted request signals its original event"
		);
		efi_block_test_check(
			efi_event_check(domain,first_event)==EFI_NOT_READY&&efi_event_check(domain,second_event)==EFI_NOT_READY,
			"aborted tokens are signaled exactly once"
		);
	}
	efi_block_test_check(efi_block_test_idle(domain),"cancelled media queue releases its worker and temporary references");
	(void)efi_block_fixture_counts(fixture,slot,&after);
	efi_block_test_check(after.writes==before.writes,"a cancelled queued write never reaches the physical device");
	if(reset&&call.finished)efi_block_test_check(
		after.extended_resets==before.extended_resets+1,
		"Reset2 performs real extended verification after draining requests"
	);
done:
	if(first_event)(void)efi_event_close(domain,first_event);
	if(second_event)(void)efi_event_close(domain,second_event);
	if(scratch)(void)efi_domain_free_owned(domain,scratch,pages);
}

static void event_lifetime_test(efi_block_fixture*fixture,efi_domain*domain){
	efi_media_test_interfaces interfaces;
	uintn_t scratch=0,event=0,replacement=0;
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	if(!efi_block_test_interfaces(domain,fixture->disks[BLOCK_PARENT_512]->registry_id,&interfaces))return;
	if(efi_domain_allocate_owned(domain,efi_bs_data,2,VM_READ|VM_WRITE,&scratch))return;
	if(efi_event_create(domain,0,0,0,0,&event))goto done;
	if(efi_block_fixture_gate_arm_owner(fixture,BLOCK_PARENT_512,BIO_READ,state))goto done;
	uint64_t args[8]={interfaces.block2,interfaces.media.media_id,8,write_token(domain,scratch,event),512,scratch+PAGE_SIZE};
	efi_block_test_check(
		!efi_block_test_invoke(domain,EFI_BLOCK_READ_EX,args)&&efi_block_test_wait_gate(fixture,BLOCK_PARENT_512),
		"hold an event-owned request in the driver"
	);
	efi_block_test_check(!efi_event_close(domain,event),"closing a pending token event removes only its public registry reference");
	efi_block_test_check(!efi_event_create(domain,0,0,0,0,&replacement)&&replacement!=event,"an in-flight event pin prevents backing-address reuse");
	efi_block_fixture_gate_release(fixture,BLOCK_PARENT_512);
	efi_block_test_check(
		efi_block_test_wait_status(domain,scratch,EFI_SUCCESS)&&efi_block_test_idle(domain),
		"closed-event I/O safely completes and releases its private pin"
	);
	efi_block_test_check(efi_event_check(domain,replacement)==EFI_NOT_READY,"late completion cannot signal a replacement event");
	event=0;
done:
	efi_block_fixture_gate_release(fixture,BLOCK_PARENT_512);
	(void)efi_block_test_idle(domain);
	if(event)(void)efi_event_close(domain,event);
	if(replacement)(void)efi_event_close(domain,replacement);
	if(scratch)(void)efi_domain_free_owned(domain,scratch,2);
}

static void teardown_test(efi_block_fixture*fixture,efi_block_check_fn check,bool gate_discovery,bool abort){
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	uintn_t scratch=0,event=0;
	task*control=NULL;
	efi_provider_instance*pin=NULL;
	media_control_call call={.domain=domain,.destroy=!abort,.abort=abort};
	discovery_stop_gate stop_gate={0};
	efi_block_state*state=NULL;
	efi_media_test_interfaces interfaces;
	completion_init(&stop_gate.entered,"efi-domain-discovery-stop-entered");
	completion_init(&stop_gate.release,"efi-domain-discovery-stop-release");
	if(!domain||efi_execution_tables_create(domain))goto done;
	if(gate_discovery){
		domain->test_discovery_stop_hook=hold_discovery_stop;
		domain->test_discovery_stop_data=&stop_gate;
	}
	if(!efi_block_test_interfaces(domain,fixture->disks[BLOCK_PARENT_512]->registry_id,&interfaces))goto done;
	state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	if(efi_domain_allocate_owned(domain,efi_bs_data,2,VM_READ|VM_WRITE,&scratch)||efi_event_create(domain,0,0,0,0,&event))goto done;
	if(efi_block_fixture_gate_arm_owner(fixture,BLOCK_PARENT_512,BIO_READ,state))goto done;
	uint64_t args[8]={interfaces.block2,interfaces.media.media_id,8,write_token(domain,scratch,event),512,scratch+PAGE_SIZE};
	check(
		!efi_block_test_invoke(domain,EFI_BLOCK_READ_EX,args)&&efi_block_test_wait_gate(fixture,BLOCK_PARENT_512),
		"start an asynchronous request before Runtime destruction"
	);
	if(abort){
		/* The discovery worker may destroy an aborted Runtime; keep its
		 * providers alive until the abort cancellation checks finish. */
		pin=efi_provider_call_get(domain,EFI_PROVIDER_TIMER,EFI_PROVIDER_CALL_INVOKE);
		if(!check(pin!=NULL,"pin Runtime providers across the abort"))goto done;
	}
	control=task_create_kernel_ex("efi-media-destroy",control_worker,&call,TASK_PRIORITY_DEFAULT,false);
	if(!control||task_start(control)){
		if(control)task_free(control),control=NULL;
		goto done;
	}
	efi_domain_info info;
	uint8_t value;
	bool dying=false;
	if(abort){
		int code=-1;
		check(!selftest_task_join(control,&code)&&!code,"abort worker returns after publishing the dying state");
		control=NULL;
		dying=!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DYING;
		check(dying,"abort marks the Runtime DYING before provider teardown");
		check(
			wait_request_cancelled(domain,10000),
			"abort cancels the running block request before the image exits"
		);
		efi_block_fixture_gate_release(fixture,BLOCK_PARENT_512);
		if(pin)efi_provider_call_put(domain,pin);
		pin=NULL;
		int destroy_status=efi_domain_destroy(domain);
		if(destroy_status&&destroy_status!=EALREADY)
			log_error("aborted Runtime destroy returned %s",strerror(destroy_status));
		check(
			!destroy_status||destroy_status==EALREADY,
			"aborted Runtime teardown drains cancelled I/O"
		);
		check(
			!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
			"aborted Runtime releases all protocol and token pages exactly once"
		);
		goto done;
	}else if(gate_discovery){
		bool stop_entered=wait_for_completion_timeout(&stop_gate.entered,60000)==0;
		check(stop_entered,"teardown reaches the discovery-stop gate while block I/O is held");
		dying=!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DYING;
		check(dying,"domain enters DYING before discovery-stop waits");
		bool cancelled=stop_entered&&dying&&wait_request_cancelled(domain,10000);
		check(
			cancelled,"teardown cancels the running block request before waiting for provider discovery"
		);
	}else{
		check(wait_cancelled(domain),"destruction cancels providers before tearing down their mappings");
		dying=!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DYING;
	}
	check(
		dying&&!call.finished&&
		!mm_copy_from_user(domain->mm,&value,scratch+PAGE_SIZE,1),
		"the dying Runtime retains its page table until in-flight I/O no longer uses it"
	);
	efi_block_fixture_gate_release(fixture,BLOCK_PARENT_512);
	if(gate_discovery)complete_all(&stop_gate.release);
	int code=-1;
	check(
		!selftest_task_join(control,&code)&&!code&&!call.destroy_status,
		"Runtime destruction finishes after the driver releases its buffers"
	);
	control=NULL;
	check(
		!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
		"teardown releases all protocol and token pages exactly once"
	);
done:
	efi_block_fixture_gate_release(fixture,BLOCK_PARENT_512);
	complete_all(&stop_gate.release);
	if(control)(void)selftest_task_join(control,NULL);
	if(pin)efi_provider_call_put(domain,pin);
	if(domain){
		domain->test_discovery_stop_hook=NULL;
		domain->test_discovery_stop_data=NULL;
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

static void cross_runtime_rmw(efi_block_fixture*fixture,efi_domain*domain){
	efi_domain*other=efi_domain_create(9,EFI_EXECUTION_EL0);
	efi_media_test_interfaces first,second;
	uintn_t memory_a=0,memory_b=0,event_a=0,event_b=0;
	uint8_t*sector=fixture->backends[EFI_BLOCK_FIXTURE_512].data+8*512;
	uint8_t saved_a=sector[1],saved_b=sector[2],value_a=0xA1,value_b=0xB2;
	efi_block_state*state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	if(!other||efi_execution_tables_create(other))goto done;
	if(!efi_block_test_interfaces(domain,fixture->disks[BLOCK_PARENT_512]->registry_id,&first)||
		!efi_block_test_interfaces(other,fixture->disks[BLOCK_PARENT_512]->registry_id,&second))goto done;
	if(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&memory_a)||
		efi_domain_allocate_owned(other,efi_bs_data,1,VM_READ|VM_WRITE,&memory_b))goto done;
	if(efi_event_create(domain,0,0,0,0,&event_a)||efi_event_create(other,0,0,0,0,&event_b))goto done;
	(void)mm_copy_to_user(domain->mm,memory_a+128,&value_a,1);
	(void)mm_copy_to_user(other->mm,memory_b+128,&value_b,1);
	(void)write_token(domain,memory_a,event_a);
	(void)write_token(other,memory_b,event_b);
	if(efi_block_fixture_gate_arm_owner(fixture,BLOCK_PARENT_512,BIO_READ,state))goto done;
	uint64_t args[8]={first.disk2,first.media.media_id,8*512+1,memory_a,1,memory_a+128};
	efi_block_test_check(!efi_block_test_invoke(domain,EFI_DISK_WRITE_EX,args),"queue the first Runtime's partial-block raw write");
	if(!efi_block_test_wait_gate(fixture,BLOCK_PARENT_512))goto done;
	args[0]=second.disk2,args[1]=second.media.media_id,args[2]=8*512+2,args[3]=memory_b,args[5]=memory_b+128;
	efi_block_test_check(
		!efi_block_test_invoke(other,EFI_DISK_WRITE_EX,args),"a second Runtime queues an adjacent-byte write without false permanent protection"
	);
	efi_block_test_check(efi_event_check(other,event_b)==EFI_NOT_READY,"the second raw RMW waits for the first Runtime's ancestor guard");
	efi_block_fixture_gate_release(fixture,BLOCK_PARENT_512);
	efi_block_test_check(
		efi_block_test_wait_status(domain,memory_a,EFI_SUCCESS)&&efi_block_test_wait_status(other,memory_b,EFI_SUCCESS),
		"both Runtime writes complete after serialized whole-block RMW"
	);
	efi_block_test_check(efi_block_test_idle(domain)&&efi_block_test_idle(other),"cross-Runtime raw writers release both workers and claims");
	efi_block_test_check(sector[1]==value_a&&sector[2]==value_b,"adjacent-byte raw writes preserve each other's update");
done:
	efi_block_fixture_gate_release(fixture,BLOCK_PARENT_512);
	(void)efi_block_test_idle(domain);
	if(other&&efi_provider_state(other,EFI_PROVIDER_BLOCK))(void)efi_block_test_idle(other);
	sector[1]=saved_a,sector[2]=saved_b;
	if(event_a)(void)efi_event_close(domain,event_a);
	if(event_b)(void)efi_event_close(other,event_b);
	if(memory_a)(void)efi_domain_free_owned(domain,memory_a,1);
	if(other){
		efi_block_test_check(!efi_domain_destroy(other),"release the competing raw-write Runtime");
		efi_domain_unref(other);
	}
}

typedef struct media_idle_gate{
	completion entered,release;
}media_idle_gate;

typedef struct worker_start_gate{
	completion entered,release;
}worker_start_gate;

static void hold_idle_worker(void*data){
	media_idle_gate*gate=data;
	complete(&gate->entered);
	(void)selftest_wait_completion(&gate->release);
}

static void hold_worker_start(void*data){
	worker_start_gate*gate=data;
	complete(&gate->entered);
	(void)selftest_wait_completion(&gate->release);
}

static void arm_worker_start(efi_block_state*state,worker_start_gate*gate){
	completion_init(&gate->entered,"efi-media-start-entered");
	completion_init(&gate->release,"efi-media-start-release");
	spinlock_lock(&state->queue_lock);
	state->test_worker_start=hold_worker_start;
	state->test_worker_start_data=gate;
	spinlock_unlock(&state->queue_lock);
}

static void arm_idle_gate(efi_block_state*state,media_idle_gate*gate){
	completion_init(&gate->entered,"efi-media-idle-entered");
	completion_init(&gate->release,"efi-media-idle-release");
	spinlock_lock(&state->queue_lock);
	state->test_idle=hold_idle_worker;
	state->test_idle_data=gate;
	spinlock_unlock(&state->queue_lock);
}

static task*start_control(media_control_call*call){
	task*thread=task_create_kernel_ex("efi-media-control",control_worker,call,TASK_PRIORITY_DEFAULT,false);
	if(thread&&task_start(thread)){
		task_free(thread);
		thread=NULL;
	}
	return thread;
}

static bool wait_fifo_head_gate(efi_block_fixture*fixture,block_fixture_slot slot,
	sector_t sector,unsigned before_reads){
	uint64_t started=timer_read_milliseconds();
	for(;;){
		unsigned reads=0;
		if(efi_block_fixture_gate_entered(fixture,slot))return true;
		if(efi_block_fixture_sector_reads(fixture,slot,sector,&reads)||reads>before_reads)return false;
		if(timer_read_milliseconds()-started>=5000)return false;
		task_msleep(1);
	}
}

static void worker_start_test(efi_block_fixture*fixture,efi_block_check_fn check,bool abort){
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	efi_media_test_interfaces interfaces;
	efi_block_state*state=NULL;
	worker_start_gate gate={0};
	uintn_t scratch=0,events[2]={0};
	media_control_call calls[2]={0};
	task*threads[2]={0};
	efi_provider_instance*pin=NULL;
	if(!domain||efi_execution_tables_create(domain))goto done;
	if(!check(
		efi_block_test_interfaces(domain,fixture->disks[BLOCK_PARENT_512]->registry_id,&interfaces)&&
		!efi_domain_allocate_owned(domain,efi_bs_data,3,VM_READ|VM_WRITE,&scratch),
		"prepare starter reservation requests"
	))goto done;
	state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	if(!check(state!=NULL,"find the starter reservation state"))goto done;
	for(unsigned i=0;i<ARRAY_SIZE(events);i++)if(efi_event_create(domain,0,0,0,0,&events[i]))goto done;
	arm_worker_start(state,&gate);
	for(unsigned i=0;i<ARRAY_SIZE(calls);i++){
		calls[i]=(media_control_call){.domain=domain,.method=EFI_BLOCK_READ_EX};
		calls[i].args[0]=interfaces.block2;
		calls[i].args[1]=interfaces.media.media_id;
		calls[i].args[2]=8;
		calls[i].args[3]=write_token(domain,scratch+i*32,events[i]);
		calls[i].args[4]=512;
		calls[i].args[5]=scratch+PAGE_SIZE+i*512;
	}
	if(!(threads[0]=start_control(&calls[0])))goto done;
	if(!check(!selftest_wait_completion(&gate.entered),"hold the first worker after reservation"))goto release;
	spinlock_lock(&state->queue_lock);
	bool reserved=state->worker_starting&&!state->worker_present&&state->test_worker_starts==1;
	spinlock_unlock(&state->queue_lock);
	check(reserved,"reserve exactly one worker before publication");
	if(abort){
		/* The last provider call into a DYING Runtime can tear it down;
		 * keep this Runtime's provider state alive until the checks end. */
		pin=efi_provider_call_get(domain,EFI_PROVIDER_TIMER,EFI_PROVIDER_CALL_INVOKE);
		if(!check(pin!=NULL,"pin Runtime providers across the abort"))goto done;
		efi_domain_begin_abort(domain);
		spinlock_lock(&state->queue_lock);
		bool stopping=state->stopping&&state->worker_starting&&!state->worker_present;
		spinlock_unlock(&state->queue_lock);
		check(stopping,"abort observes the reserved but unpublished worker");
		complete_all(&gate.release);
		int code=-1;
		check(!selftest_task_join(threads[0],&code)&&!code&&calls[0].status==EFI_ABORTED,
			"abort rejects the request after releasing the starter");
		threads[0]=NULL;
		spinlock_lock(&state->queue_lock);
		bool cleared=!state->worker_starting&&!state->worker_present&&state->test_worker_starts==1;
		spinlock_unlock(&state->queue_lock);
		check(cleared,"abort clears the starter without publishing a worker");
		goto done;
	}
	if(!(threads[1]=start_control(&calls[1])))goto release;
	selftest_wait_while(!__atomic_load_n(&calls[1].started,__ATOMIC_ACQUIRE)){
		task_yield();
	}
	check(!__atomic_load_n(&calls[1].finished,__ATOMIC_ACQUIRE),
		"a concurrent submitter waits for worker publication");
release:
	complete_all(&gate.release);
	for(unsigned i=0;i<ARRAY_SIZE(threads);i++)if(threads[i]){
		int code=-1;
		check(!selftest_task_join(threads[i],&code)&&!code&&!calls[i].status,
			"starter requests complete after one worker is published");
		threads[i]=NULL;
	}
	if(!abort){
		check(efi_block_test_idle(domain),"published worker drains both reservation requests");
		spinlock_lock(&state->queue_lock);
		unsigned reads=state->test_read_count,starts=state->test_worker_starts;
		spinlock_unlock(&state->queue_lock);
		check(reads==2&&starts==1,"one Runtime delivers each accepted read exactly once");
	}
done:
	complete_all(&gate.release);
	if(state){
		spinlock_lock(&state->queue_lock);
		state->test_worker_start=NULL;
		state->test_worker_start_data=NULL;
		spinlock_unlock(&state->queue_lock);
	}
	for(unsigned i=0;i<ARRAY_SIZE(threads);i++)if(threads[i]){
		(void)selftest_task_join(threads[i],NULL);
		threads[i]=NULL;
	}
	if(pin)efi_provider_call_put(domain,pin);
	if(domain){
		for(unsigned i=0;i<ARRAY_SIZE(events);i++)if(events[i])(void)efi_event_close(domain,events[i]);
		if(scratch)(void)efi_domain_free_owned(domain,scratch,3);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

static void worker_reuse_test(efi_block_fixture*fixture){
	enum{PRODUCERS=8,TOKEN_STRIDE=32,SECTOR_BASE=200};
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	efi_media_test_interfaces interfaces;
	uintn_t scratch=0,events[PRODUCERS]={0};
	task*threads[PRODUCERS]={0};
	media_control_call calls[PRODUCERS]={0};
	efi_block_state*state=NULL;
	media_idle_gate idle;
	completion_init(&idle.entered,"efi-media-idle-entered");
	completion_init(&idle.release,"efi-media-idle-release");
	completion gate;
	completion_init(&gate,"efi-media-producers");
	if(!efi_block_test_check(domain&&!efi_execution_tables_create(domain),"create an independent worker-reuse Runtime"))goto done;
	if(!efi_block_test_check(
		efi_block_test_interfaces(domain,fixture->disks[BLOCK_PARENT_512]->registry_id,&interfaces)&&
		!efi_domain_allocate_owned(domain,efi_bs_data,3,VM_READ|VM_WRITE,&scratch),
		"allocate real FIFO buffers and completion tokens"
	))goto done;
	if(!efi_block_test_check(
		!efi_block_fixture_gate_arm(fixture,BLOCK_PARENT_512,BIO_READ),
		"hold the known FIFO head on its first actual-driver read"
	))goto done;
	unsigned before_reads[PRODUCERS]={0},reads=0;
	for(unsigned i=0;i<PRODUCERS;i++)if(
		efi_block_fixture_sector_reads(fixture,BLOCK_PARENT_512,SECTOR_BASE+i,&before_reads[i])
	){
		(void)efi_block_test_check(false,"snapshot dedicated FIFO sectors in the physical driver");
		goto done;
	}
	unsigned i=1;
	if(efi_event_create(domain,0,0,0,0,&events[i])){
		(void)efi_block_test_check(false,"create the sector-201 completion event");
		goto done;
	}
	calls[i]=(media_control_call){.domain=domain,.method=EFI_BLOCK_READ_EX,.gate=&gate};
	calls[i].args[0]=interfaces.block2;
	calls[i].args[1]=interfaces.media.media_id;
	calls[i].args[2]=SECTOR_BASE+i;
	calls[i].args[3]=write_token(domain,scratch+i*TOKEN_STRIDE,events[i]);
	calls[i].args[4]=512;
	calls[i].args[5]=scratch+PAGE_SIZE+i*512;
	threads[i]=task_create_kernel_ex("efi-media-producer",control_worker,&calls[i],TASK_PRIORITY_DEFAULT,false);
	if(!threads[i]||task_start(threads[i])){
		if(threads[i])task_free(threads[i]);
		threads[i]=NULL;
		(void)efi_block_test_check(false,"start sector 201 before the other FIFO producers");
		goto done;
	}
	complete_all(&gate);
	bool submitted=true;
	int first_code=-1;
	if(task_join(threads[i],&first_code)||first_code||calls[i].status)submitted=false;
	threads[i]=NULL;
	efi_block_test_check(submitted,"the known sector-201 FIFO head is accepted before later producers");
	bool head_held=wait_fifo_head_gate(fixture,BLOCK_PARENT_512,SECTOR_BASE+1,before_reads[1]);
	efi_block_test_check(head_held,"the sector-201 FIFO head is held before later producers enqueue");
	for(i=0;i<PRODUCERS;i++){
		if(i==1)continue;
		if(efi_event_create(domain,0,0,0,0,&events[i]))break;
		calls[i]=(media_control_call){.domain=domain,.method=EFI_BLOCK_READ_EX,.gate=&gate};
		calls[i].args[0]=interfaces.block2;
		calls[i].args[1]=interfaces.media.media_id;
		calls[i].args[2]=SECTOR_BASE+i;
		calls[i].args[3]=write_token(domain,scratch+i*TOKEN_STRIDE,events[i]);
		calls[i].args[4]=512;
		calls[i].args[5]=scratch+PAGE_SIZE+i*512;
		threads[i]=task_create_kernel_ex("efi-media-producer",control_worker,&calls[i],TASK_PRIORITY_DEFAULT,false);
		if(!threads[i])break;
		if(task_start(threads[i])){
			task_free(threads[i]);
			threads[i]=NULL;
			break;
		}
	}
	complete_all(&gate);
	for(i=0;i<PRODUCERS;i++){
		if(i==1)continue;
		int code=-1;
		if(!threads[i]||selftest_task_join(threads[i],&code)||code||calls[i].status)submitted=false;
		threads[i]=NULL;
	}
	efi_block_test_check(submitted,"parallel protocol callers enqueue every token while the driver remains blocked");
	efi_block_test_check(efi_block_test_wait_gate(fixture,BLOCK_PARENT_512),"one FIFO worker reaches the blocked first read");
	bool blocked=true;
	for(unsigned i=0;i<PRODUCERS;i++)blocked&=
		!efi_block_fixture_sector_reads(fixture,BLOCK_PARENT_512,SECTOR_BASE+i,&reads)&&
		reads==before_reads[i];
	efi_block_test_check(blocked,"later accepted reads cannot overtake the blocked FIFO head");
	state=efi_provider_state(domain,EFI_PROVIDER_BLOCK);
	if(!efi_block_test_check(state!=NULL,"find the FIFO worker before releasing its driver"))goto done;
	arm_idle_gate(state,&idle);
	efi_block_fixture_gate_release(fixture,BLOCK_PARENT_512);
	for(unsigned i=0;i<PRODUCERS;i++)if(events[i]){
		efi_block_test_check(efi_block_test_wait_status(domain,scratch+i*TOKEN_STRIDE,EFI_SUCCESS),"each parallel request publishes completion");
		efi_block_test_check(!efi_event_check(domain,events[i]),"each completed request signals its own retained event");
	}
	bool exactly_once=true;
	for(unsigned i=0;i<PRODUCERS;i++){
		unsigned after=0;
		if(efi_block_fixture_sector_reads(fixture,BLOCK_PARENT_512,SECTOR_BASE+i,&after)||
			after!=before_reads[i]+1){
			log_error("FIFO physical reads: sector=%u before=%u after=%u",
				SECTOR_BASE+i,before_reads[i],after);
			exactly_once=false;
		}
	}
	efi_block_test_check(exactly_once,"every accepted FIFO read reaches the physical driver exactly once");
	/* A completed burst retains a sleeping consumer, with no request or
	 * disk pins, instead of creating another task for the next call. */
	(void)selftest_wait_completion(&idle.entered);
	spinlock_lock(&state->queue_lock);
	bool warm=state->worker_present&&!state->request_count&&!state->queue;
	spinlock_unlock(&state->queue_lock);
	efi_block_test_check(warm,"a drained FIFO retains its bounded idle worker without pending requests");
	uint64_t args[8]={interfaces.block,interfaces.media.media_id,8,512,scratch+PAGE_SIZE};
	calls[0]=(media_control_call){.domain=domain,.method=EFI_BLOCK_READ};
	memcpy(calls[0].args,args,sizeof(args));
	threads[0]=start_control(&calls[0]);
	bool queued=false;
	selftest_wait_while(threads[0]){
		spinlock_lock(&state->queue_lock);
		queued=state->worker_present&&state->queue!=NULL;
		spinlock_unlock(&state->queue_lock);
		if(queued||__atomic_load_n(&calls[0].finished,__ATOMIC_ACQUIRE))break;
		task_msleep(1);
	}
	complete_all(&idle.release);
	int code=-1;
	bool reused=threads[0]&&!selftest_task_join(threads[0],&code)&&!code&&!calls[0].status;
	threads[0]=NULL;
	efi_block_test_check(queued&&reused,"a new synchronous request wakes the retained worker");
	efi_block_test_check(efi_block_test_idle(domain),"idle expiry releases the worker and its private Runtime reference");
	arm_idle_gate(state,&idle);
	efi_block_test_check(!efi_block_test_invoke(domain,EFI_BLOCK_READ,args),"a later burst creates a new worker after idle expiry");
	(void)selftest_wait_completion(&idle.entered);
	calls[0]=(media_control_call){.domain=domain,.destroy=true};
	threads[0]=start_control(&calls[0]);
	bool stopping=false;
	selftest_wait_while(threads[0]){
		spinlock_lock(&state->queue_lock);
		stopping=state->stopping;
		spinlock_unlock(&state->queue_lock);
		if(stopping||__atomic_load_n(&calls[0].finished,__ATOMIC_ACQUIRE))break;
		task_msleep(1);
	}
	complete_all(&idle.release);
	bool destroyed=threads[0]&&!selftest_task_join(threads[0],&code)&&!code&&!calls[0].destroy_status;
	threads[0]=NULL;
	efi_domain_info info={0};
	efi_block_test_check(stopping&&destroyed,"destruction wakes and drains a warm idle worker");
	efi_block_test_check(
		!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
		"warm-worker shutdown reclaims all Runtime protocol and token pages"
	);
done:
	complete_all(&gate);
	complete_all(&idle.release);
	efi_block_fixture_gate_release(fixture,BLOCK_PARENT_512);
	for(unsigned i=0;i<PRODUCERS;i++)if(threads[i])(void)selftest_task_join(threads[i],NULL);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

void efi_block_async_tests(efi_block_fixture*fixture,efi_domain*domain){
	gate_owner_test(fixture,domain);
	cross_runtime_rmw(fixture,domain);
	cancellation_test(fixture,domain,false,false);
	cancellation_test(fixture,domain,true,false);
	cancellation_test(fixture,domain,false,true);
	event_lifetime_test(fixture,domain);
	teardown_test(fixture,efi_block_test_check,false,false);
	worker_start_test(fixture,efi_block_test_check,false);
	worker_start_test(fixture,efi_block_test_check,true);
	worker_reuse_test(fixture);
}

static unsigned teardown_passed,teardown_failed;

static bool teardown_check(bool success,const char*description){
	if(success)teardown_passed++;
	else{
		teardown_failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static int efi_block_teardown_selftest(void){
	efi_block_fixture*fixture=zalloc(sizeof(*fixture));
	teardown_passed=teardown_failed=0;
	selftest_watchdog_arm(selftest_wait_budget());
	teardown_check(fixture!=NULL,"allocate block media for teardown cancellation");
	if(fixture&&teardown_check(!efi_block_fixture_create(fixture),"create block media for teardown cancellation")){
		teardown_test(fixture,teardown_check,true,false);
		teardown_test(fixture,teardown_check,false,true);
		teardown_check(!efi_block_fixture_destroy(fixture),"release block media after teardown cancellation");
	}
	free(fixture);
	selftest_watchdog_disarm();
	log_info(
		"EFI block teardown self test done: %u passed, %u failed",teardown_passed,teardown_failed
	);
	return teardown_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_block_teardown,"efi-block-teardown","cancel block I/O before discovery-stop wait",
	efi_block_teardown_selftest,SELFTEST_EXPLICIT
);

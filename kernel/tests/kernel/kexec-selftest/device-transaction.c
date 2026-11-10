/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"kexec-test-private.h"
#include<kernel/core/device-handoff.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>

static const driver lifetime_driver={.id="handoff-lifetime",.type=DRIVER_GENERIC};

static void test_device_lifetime(void){
	device*dev=device_create_by_driver(&lifetime_driver);
	if(!kexec_check(dev!=NULL,"allocate a real base-device lifecycle fixture"))return;
	strlcpy(dev->id,"handoff-lifetime",sizeof(dev->id));
	bool registered=!device_register(drv_system,dev);
	if(!kexec_check(registered,"publish the base device before taking the handoff snapshot"))goto done;
	dma_addr_t address;
	void*buffer=dma_alloc_coherent(dev,PAGE_SIZE,&address);
	if(kexec_check(buffer!=NULL,"retain a real DMA allocation without a shutdown provider")){
		device_handoff_plan*unsupported=device_handoff_prepare();
		kexec_check(!unsupported&&errno==ENOTSUP,"uncovered DMA ownership rejects handoff before changing hardware");
		if(unsupported)device_handoff_destroy(unsupported);
		dma_free_coherent(dev,PAGE_SIZE,buffer,address);
	}
	device_handoff_plan*plan=device_handoff_prepare();
	if(!kexec_check(plan!=NULL,"pin device topology while the fixture remains published"))goto done;
	kexec_check(device_unregister(dev)==EBUSY,"handoff refuses unpublication before a remove callback can run");
	kexec_check(device_find_by_id(dev->id)==dev&&dev->parent==drv_system,"refused hot removal retains published device and parent");
	kexec_check(driver_call_remove(dev)==EBUSY&&dev->status==DEVICE_STOPPED,"handoff prevents direct device removal without changing state");
	kexec_check(!device_handoff_destroy(plan),"release topology reservation before ordinary device removal");
done:
	if(registered&&!kexec_check(!device_unregister(dev),"the retained device can be removed after cancellation"))return;
	free(dev);
}

typedef enum handoff_test_phase{
	HANDOFF_TEST_PREPARE,
	HANDOFF_TEST_DRAIN,
	HANDOFF_TEST_ROLLBACK,
	HANDOFF_TEST_RELEASE,
}handoff_test_phase;

typedef struct handoff_test_event{
	handoff_test_phase phase;
	unsigned id;
	unsigned live;
}handoff_test_event;

typedef struct handoff_test_device{
	unsigned id;
	int prepare_error;
	int drain_error;
}handoff_test_device;

static handoff_test_event events[32];
static size_t event_count;
static unsigned live;
static device_handoff_plan*active_test_plan;
static bool nested_busy;

static void remember(handoff_test_phase phase,unsigned id){
	if(event_count<ARRAY_SIZE(events))events[event_count++]=(handoff_test_event){phase,id,live};
}

static int prepare_device(device_handoff_participant*participant,void**out){
	handoff_test_device*device=participant->context;
	unsigned*resource=malloc(sizeof(*resource));
	if(!resource)return ENOMEM;
	*resource=device->id;
	*out=resource;
	live|=1U<<device->id;
	remember(HANDOFF_TEST_PREPARE,device->id);
	return device->prepare_error;
}

static int drain_device(device_handoff_participant*participant,void*resource){
	handoff_test_device*device=participant->context;
	(void)resource;
	remember(HANDOFF_TEST_DRAIN,device->id);
	nested_busy&=device_handoff_cancel(active_test_plan)==EBUSY;
	return device->drain_error;
}

static void rollback_device(device_handoff_participant*participant,void*resource){
	handoff_test_device*device=participant->context;
	(void)resource;
	remember(HANDOFF_TEST_ROLLBACK,device->id);
}

static void release_device(device_handoff_participant*participant,void*resource){
	handoff_test_device*device=participant->context;
	remember(HANDOFF_TEST_RELEASE,device->id);
	free(resource);
	live&=~(1U<<device->id);
}

static int stop_device(device_handoff_participant*participant,void*resource){
	(void)participant;
	(void)resource;
	return EIO;
}

static const device_handoff_ops test_ops={
	.prepare=prepare_device,
	.drain=drain_device,
	.rollback=rollback_device,
	.release=release_device,
	.stop=stop_device,
};

static void test_shutdown_phases(void){
	handoff_test_device source={.id=1},translator={.id=2};
	device_handoff_participant producer={.name="phase-test-producer",.ops=&test_ops,.context=&source};
	device_handoff_participant late={
		.name="phase-test-irq",
		.ops=&test_ops,
		.context=&translator,
		.phase=DEVICE_HANDOFF_INTERRUPT_TRANSLATOR,
	};
	bool first=!device_handoff_register(&producer);
	bool second=first&&!device_handoff_register(&late);
	if(!kexec_check(second,"register ordinary and interrupt DMA phases in reverse stop priority"))goto done;
	event_count=live=0;
	device_handoff_plan*plan=device_handoff_prepare();
	if(kexec_check(plan!=NULL,"prepare a real handoff snapshot with distinct shutdown phases")){
		kexec_check(event_count==2&&events[0].id==1&&events[1].id==2,"ordinary producers precede independent interrupt translators");
		(void)device_handoff_destroy(plan);
	}
	device_handoff_participant*dependencies[]={&producer};
	if(second){
		(void)device_handoff_unregister(&late);
		second=false;
	}
	late.suppliers=dependencies;
	late.supplier_count=1;
	second=!device_handoff_register(&late);
	event_count=live=0;
	plan=second?device_handoff_prepare():NULL;
	if(kexec_check(plan!=NULL,"retain a real dependency across shutdown phases")){
		kexec_check(event_count==2&&events[0].id==2&&events[1].id==1,"supplier lifetime overrides the phase preference");
		(void)device_handoff_destroy(plan);
	}
done:
	if(second)(void)device_handoff_unregister(&late);
	if(first)(void)device_handoff_unregister(&producer);
}

typedef struct mutation_wait_fixture{
	completion entered;
	completion release;
	int error;
}mutation_wait_fixture;

static int mutation_worker(void*context){
	mutation_wait_fixture*fixture=context;
	fixture->error=device_handoff_mutation_begin();
	complete(&fixture->entered);
	if(fixture->error)return fixture->error;
	(void)wait_for_completion(&fixture->release);
	task_msleep(20);
	device_handoff_mutation_end();
	return 0;
}

static void test_prepare_wait(void){
	mutation_wait_fixture fixture={.error=EINPROGRESS};
	completion_init(&fixture.entered,"handoff-mutation-entered");
	completion_init(&fixture.release,"handoff-mutation-release");
	task*worker=task_create_kernel_ex("handoff-mutation",mutation_worker,&fixture,TASK_PRIORITY_DEFAULT,false);
	if(!kexec_check(worker!=NULL,"prepare a concurrent device lifecycle operation"))return;
	if(!kexec_check(!task_start(worker),"start a real lifecycle operation before scheduler reservation")){
		task_free(worker);
		return;
	}
	bool entered=!selftest_wait_completion(&fixture.entered);
	if(kexec_check(entered&&!fixture.error,"the worker owns the real mutation barrier")){
		device_handoff_plan*plan=device_handoff_prepare_timeout(0);
		kexec_check(!plan&&errno==EBUSY,"zero-timeout prepare keeps nonblocking mutation refusal");
		if(plan)(void)device_handoff_destroy(plan);
		plan=device_handoff_prepare_timeout(5);
		kexec_check(!plan&&errno==ETIMEDOUT,"a bounded prepare cannot capture an unfinished callback");
		if(plan)(void)device_handoff_destroy(plan);
		complete(&fixture.release);
		plan=device_handoff_prepare_timeout(1000);
		kexec_check(plan!=NULL,"normal scheduling retires the callback while prepare waits");
		if(plan)kexec_check(!device_handoff_destroy(plan),"release the snapshot captured after callback retirement");
	}else complete(&fixture.release);
	kexec_check(!task_join(worker,NULL),"join the lifecycle worker without a retained reservation");
}

typedef struct drain_wait_fixture{
	unsigned delay_ms;
	unsigned drained;
	unsigned rolled_back;
	unsigned released;
}drain_wait_fixture;

static int prepare_wait_device(device_handoff_participant*participant,void**resource){
	(void)participant;
	*resource=NULL;
	return 0;
}

static int drain_wait_device(device_handoff_participant*participant,void*resource){
	drain_wait_fixture*fixture=participant->context;
	(void)resource;
	task_msleep(fixture->delay_ms);
	fixture->drained++;
	return 0;
}

static void rollback_wait_device(device_handoff_participant*participant,void*resource){
	drain_wait_fixture*fixture=participant->context;
	(void)resource;
	fixture->rolled_back++;
}

static void release_wait_device(device_handoff_participant*participant,void*resource){
	drain_wait_fixture*fixture=participant->context;
	(void)resource;
	fixture->released++;
}

static int stop_wait_device(device_handoff_participant*participant,void*resource){
	(void)participant;
	(void)resource;
	return 0;
}

static const device_handoff_ops drain_wait_ops={
	.prepare=prepare_wait_device,
	.drain=drain_wait_device,
	.rollback=rollback_wait_device,
	.release=release_wait_device,
	.stop=stop_wait_device,
};

static void test_drain_wait(void){
	drain_wait_fixture slow={.delay_ms=20},fast={0};
	device_handoff_participant first={
		.name="drain-wait-slow",.ops=&drain_wait_ops,.context=&slow
	};
	device_handoff_participant second={
		.name="drain-wait-fast",.ops=&drain_wait_ops,.context=&fast
	};
	/* Equal-phase participants drain in reverse registration order. */
	bool second_registered=!device_handoff_register(&second);
	bool first_registered=second_registered&&!device_handoff_register(&first);
	if(kexec_check(first_registered,"register devices for a bounded drain")){
		device_handoff_plan*plan=device_handoff_prepare();
		if(kexec_check(plan!=NULL,"prepare the bounded drain participants")){
			kexec_check(device_handoff_drain_timeout(plan,5)==ETIMEDOUT,
				"a drain deadline stops before the next device");
			kexec_check(slow.drained==1&&fast.drained==0,
				"no drain starts after the deadline expires");
			kexec_check(slow.rolled_back==1&&slow.released==1&&
				fast.rolled_back==0&&fast.released==1,
				"timeout rolls back only drained devices and releases all snapshots");
			kexec_check(!device_handoff_destroy(plan),
				"destroy the timed-out drain plan");
		}
	}
	if(first_registered)(void)device_handoff_unregister(&first);
	if(second_registered)(void)device_handoff_unregister(&second);
}

void kexec_test_device_transactions(void){
	handoff_test_device provider={.id=1},consumer={.id=2},leaf={.id=3};
	device_handoff_participant first={.name="handoff-test-provider",.ops=&test_ops,.context=&provider};
	device_handoff_participant*consumer_suppliers[]={&first};
	device_handoff_participant second={
		.name="handoff-test-consumer",
		.ops=&test_ops,
		.context=&consumer,
		.suppliers=consumer_suppliers,
		.supplier_count=1,
	};
	device_handoff_participant*leaf_suppliers[]={&second};
	device_handoff_participant third={
		.name="handoff-test-leaf",
		.ops=&test_ops,
		.context=&leaf,
		.suppliers=leaf_suppliers,
		.supplier_count=1,
	};
	device_handoff_participant*self_suppliers[]={&first};
	first.suppliers=self_suppliers;
	first.supplier_count=1;
	kexec_check(device_handoff_register(&first)==ELOOP,"self-dependent handoff participants cannot enter the registry");
	first.suppliers=NULL;
	first.supplier_count=0;
	kexec_check(device_handoff_register(&second)==ENODEV,"a missing supplier fails before registration");
	bool registered_first=!device_handoff_register(&first);
	bool registered_second=registered_first&&!device_handoff_register(&second);
	bool registered_third=registered_second&&!device_handoff_register(&third);
	if(!kexec_check(registered_third,"register a real consumer/supplier handoff dependency chain"))goto cleanup;
	device_handoff_plan*plan=NULL;
	kexec_check(!device_handoff_mutation_begin(),"begin a real device lifecycle mutation");
	plan=device_handoff_prepare();
	kexec_check(!plan&&errno==EBUSY,"in-flight device publication prevents an unsafe handoff snapshot");
	device_handoff_mutation_end();
	if(plan)device_handoff_destroy(plan);
	leaf.prepare_error=ENOMEM;
	event_count=live=0;
	plan=device_handoff_prepare();
	kexec_check(!plan&&errno==ENOMEM&&!live,"partially prepared resources are released after prepare failure");
	kexec_check(
		event_count==2&&events[0].phase==HANDOFF_TEST_PREPARE&&events[1].phase==HANDOFF_TEST_RELEASE,
		"failed preparation does not invoke drain or hardware rollback"
	);
	if(plan)device_handoff_destroy(plan);
	leaf.prepare_error=0;
	consumer.drain_error=EIO;
	event_count=live=0;
	plan=device_handoff_prepare();
	if(!kexec_check(plan!=NULL,"prepare actual pinned participants and their resource snapshots"))goto cleanup;
	active_test_plan=plan;
	nested_busy=true;
	kexec_check(event_count==3&&events[0].id==3&&events[1].id==2&&events[2].id==1,"prepare consumers before the suppliers that must survive them");
	kexec_check(first.pins==1&&second.pins==1&&third.pins==1,"prepared snapshots pin participant lifetimes");
	kexec_check(!device_handoff_prepare_timeout(1000)&&errno==EBUSY,"a competing reservation is refused without waiting for its owner");
	kexec_check(device_handoff_mutation_begin()==EBUSY,"prepared handoff blocks new lifecycle operations");
	kexec_check(device_handoff_unregister(&first)==EBUSY,"a retained supplier cannot be unregistered");
	kexec_check(device_handoff_stop(plan)==EBUSY,"hardware stop requires successfully drained devices");
	kexec_check(device_handoff_drain(plan)==EIO,"propagate the concrete drain failure");
	kexec_check(nested_busy,"callbacks run outside plan locks and reject nested cancellation");
	kexec_check(device_handoff_get_state(plan)==DEVICE_HANDOFF_CANCELLED&&!live,"failed drain cancels, releases resources and unpins registry");
	kexec_check(event_count==10&&events[5].phase==HANDOFF_TEST_ROLLBACK&&events[5].id==2&&events[6].id==3,"rollback started drain callbacks in reverse order");
	kexec_check(events[5].live==14&&events[6].live==14,"supplier resources survive every consumer rollback before release");
	kexec_check(!device_handoff_cancel(plan)&&!device_handoff_destroy(plan),"failed drain cleanup is idempotent");
	plan=NULL;
	consumer.drain_error=0;
	event_count=live=0;
	plan=device_handoff_prepare();
	if(!kexec_check(plan!=NULL,"retry with the same retained participants after failed drain"))goto cleanup;
	active_test_plan=plan;
	kexec_check(!device_handoff_drain(plan)&&device_handoff_get_state(plan)==DEVICE_HANDOFF_DRAINED,"drain the dependency chain reversibly");
	kexec_check(!device_handoff_cancel(plan)&&!live,"cancelling successful drain rolls back all resources");
	kexec_check(event_count==12&&events[6].id==1&&events[7].id==2&&events[8].id==3,"resume suppliers before their consumers");
	kexec_check(events[6].live==14&&events[7].live==14&&events[8].live==14,"all prepared data is retained through complete rollback");
	kexec_check(!device_handoff_destroy(plan),"destroy a fully cancelled device handoff");
	plan=NULL;
cleanup:
	active_test_plan=NULL;
	if(registered_third)kexec_check(!device_handoff_unregister(&third),"release dependency leaf registration");
	if(registered_second)kexec_check(!device_handoff_unregister(&second),"release dependency consumer registration");
	if(registered_first)kexec_check(!device_handoff_unregister(&first),"release dependency supplier registration");
	test_device_lifetime();
	test_shutdown_phases();
	test_prepare_wait();
	test_drain_wait();
}

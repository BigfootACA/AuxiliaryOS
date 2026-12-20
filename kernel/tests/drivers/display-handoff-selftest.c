/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-handoff-test"
#include<kernel/interaction/display/display-handoff.h>
#include<kernel/tests/selftest.h>
#include"../../uefi/providers/provider-handoff.h"
#include"../../uefi/providers/discovery.h"
#include"../../uefi/providers/provider-private.h"
#include"../../uefi/providers/call-private.h"
#include"../../uefi/providers/display/display-private.h"
#include"../../uefi/execution/execution-private.h"

typedef struct handoff_fixture{
	display_device display;
	device dev;
	uint32_t pixels[16];
	void*scanout;
	unsigned releases;
	bool fail_prepare;
	bool fail_drain;
	bool fail_rollback;
	/* The first refuse_count framebuffers offered for reservation fail with refuse_error. */
	unsigned refuse_count;
	int refuse_error;
	unsigned prepares;
	unsigned reserves;
	unsigned unreserves;
	uint64_t refused;
	uint64_t reserved;
	uint64_t unreserved;
}handoff_fixture;

typedef struct scanout_snapshot{
	void*original;
	void*target;
}scanout_snapshot;

static unsigned passed,failed;

/* Every live Runtime follows the global display inventory; stop discovery
 * while the fixture is published, then let those Runtimes refresh after it. */
static void pause_other_discovery(void){
	efi_domain*domains[8];
	uint64_t cursor=0,next=0;
	for(;;){
		size_t count=efi_domain_list_get(domains,ARRAY_SIZE(domains),cursor,&next);
		for(size_t i=0;i<count;i++){
			efi_provider_discovery_stop(domains[i]);
			efi_domain_unref(domains[i]);
		}
		if(!next)break;
		cursor=next;
	}
}

static void resume_other_discovery(void){
	efi_domain*domains[8];
	uint64_t cursor=0,next=0;
	for(;;){
		size_t count=efi_domain_list_get(domains,ARRAY_SIZE(domains),cursor,&next);
		for(size_t i=0;i<count;i++){
			(void)efi_provider_discovery_start(domains[i]);
			efi_domain_unref(domains[i]);
		}
		if(!next)break;
		cursor=next;
	}
}

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static handoff_fixture*fixture_from(device*dev){
	return container_of(dev->data,handoff_fixture,display);
}

static int prepare(device*dev,const display_handoff_frame*frame,void**prepared){
	handoff_fixture*fixture=fixture_from(dev);
	scanout_snapshot*snapshot=zalloc(sizeof(*snapshot));
	if(!snapshot)return ENOMEM;
	fixture->prepares++;
	snapshot->original=fixture->scanout;
	snapshot->target=mm_pinned_data(frame->memory);
	*prepared=snapshot;
	return fixture->fail_prepare?EIO:0;
}

static int drain(device*dev,void*prepared){
	handoff_fixture*fixture=fixture_from(dev);
	scanout_snapshot*snapshot=prepared;
	fixture->scanout=snapshot->target;
	return fixture->fail_drain?EIO:0;
}

static int rollback(device*dev,void*prepared){
	handoff_fixture*fixture=fixture_from(dev);
	scanout_snapshot*snapshot=prepared;
	if(fixture->fail_rollback)return EIO;
	fixture->scanout=snapshot->original;
	return 0;
}

static void release(device*dev,void*prepared){
	fixture_from(dev)->releases++;
	free(prepared);
}

static int commit(device*dev,void*prepared){
	(void)dev;
	(void)prepared;
	return 0;
}

static int set_mode(device*dev,const display_mode*mode){
	(void)dev;
	(void)mode;
	return 0;
}

static int reserve(device*dev,mm_pinned_region*memory){
	handoff_fixture*fixture=fixture_from(dev);
	if(fixture->reserves++<fixture->refuse_count){
		fixture->refused=mm_pinned_phys(memory);
		return fixture->refuse_error;
	}
	fixture->reserved=mm_pinned_phys(memory);
	return 0;
}

static int unreserve(device*dev,mm_pinned_region*memory){
	handoff_fixture*fixture=fixture_from(dev);
	fixture->unreserves++;
	fixture->unreserved=mm_pinned_phys(memory);
	return 0;
}

static const display_handoff_ops handoff_ops={
	.prepare=prepare,.drain=drain,.rollback=rollback,.release=release,.commit=commit,
	.reserve=reserve,.unreserve=unreserve,
};
static const display_ops display_methods={.set_mode=set_mode,.handoff=&handoff_ops};
static display_driver test_driver={.driver={.id="display-handoff-test",.type=DRIVER_DISPLAY},.ops=&display_methods};
static const display_mode modes[]={
	{.id=0,.width=4,.height=4,.stride=16,.buffer_length=64,.format=FORMAT_BGRA8888},
	{.id=1,.width=2,.height=2,.stride=8,.buffer_length=16,.format=FORMAT_BGRA8888},
};

static void transactions(handoff_fixture*fixture,mm_pinned_region*memory){
	display_endpoint*endpoint=fixture->display.endpoint;
	display_handoff_frame frame={.memory=memory,.mode=modes[0]};
	display_handoff*handoff=NULL,*other=NULL;
	fixture->fail_prepare=true;
	check(display_handoff_prepare(endpoint,&frame,&handoff)==EIO&&!handoff&&fixture->releases==1,
		"partial backend preparation releases its resources without retaining a display reservation");
	fixture->fail_prepare=false;
	if(!check(!display_handoff_prepare(endpoint,&frame,&handoff),"prepare a native scanout with an independently pinned physical buffer"))return;
	check(display_handoff_commit(handoff)==EINVAL,"commit before drain is rejected");
	check(display_handoff_prepare(endpoint,&frame,&other)==EBUSY&&!other,"one endpoint cannot be handed to two owners");
	check(display_mode_set(&fixture->dev,1)==EBUSY&&display_endpoint_mode_set(endpoint,1)==EBUSY,
		"both direct and endpoint mode entry points honor the handoff reservation");
	check(display_device_unregister(&fixture->display)==EBUSY,"hardware unplug cannot invalidate a prepared physical scanout");
	fixture->fail_drain=true;
	check(display_handoff_drain(handoff)==EIO&&fixture->scanout==mm_pinned_data(memory),"a partial hardware rebind retains the new scanout on failure");
	check(display_handoff_commit(handoff)==EINVAL,"failed drain cannot cross the irreversible commit boundary");
	fixture->fail_rollback=true;
	check(display_handoff_release(handoff)==EIO,"failed rollback prevents releasing framebuffer ownership");
	check(display_endpoint_handoff_recover(endpoint)==EBUSY,"a live caller still owns its failed transaction");
	display_handoff_abandon(handoff);
	handoff=NULL;
	check(display_endpoint_handoff_recover(endpoint)==EIO,"endpoint recovery keeps the physical pin when hardware restoration still fails");
	uint32_t*pixel=mm_pinned_data(memory);
	pixel[0]=UINT32_C(0x12345678);
	check(*(uint32_t*)fixture->scanout==pixel[0],"retained scanout still follows actual writes after its original caller abandons it");
	fixture->fail_rollback=false;
	check(
		!display_endpoint_handoff_recover(endpoint)&&fixture->scanout==fixture->pixels,
		"confirmed recovery restores the original scanout and releases the reservation"
	);
	check(display_endpoint_handoff_recover(endpoint)==ENOENT,"completed recovery leaves no dangling transaction");
	fixture->fail_drain=false;
	if(!check(!display_handoff_prepare(endpoint,&frame,&handoff)&&!display_handoff_drain(handoff),"a fresh native rebind succeeds after recovery")){
		(void)display_handoff_release(handoff);
		return;
	}
	check(fixture->scanout==mm_pinned_data(memory),"native scanout uses the exact same buffer without a compositor copy");
	check(!display_handoff_release(handoff)&&fixture->scanout==fixture->pixels,"normal cancellation restores hardware before dropping its storage pin");
	check(!display_mode_set(&fixture->dev,1),"ordinary mode changes resume after cancellation");
}

static void provider_reservations(handoff_fixture*fixture){
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a Runtime for actual provider handoff reservation"))return;
	efi_provider_handoff*handoff=NULL;
	bool retried=false,scratch=false;
	fixture->refuse_count=1;
	fixture->refuse_error=EBUSY;
	if(!check(!efi_execution_tables_create(domain),"create real GOP and the other Runtime providers"))goto done;
	retried=fixture->reserves==2&&fixture->refused&&fixture->reserved&&
		fixture->reserved<fixture->refused;
	scratch=fixture->reserves==1&&fixture->refused&&!fixture->reserved;
	check(retried||scratch,
		"a GOP retries below a busy scanout or publishes scratch when lower memory is exhausted");
	efi_provider_discovery_stop(domain);
	efi_provider_instance*timer=NULL;
	mutex_lock_uninterruptible(&domain->provider_lock);
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(instance->ready&&instance->ops->type==EFI_PROVIDER_TIMER){
			timer=instance;
			break;
		}
	}
	mutex_unlock(&domain->provider_lock);
	if(check(timer!=NULL,"find the real timer provider whose callback lock gates handoff")){
		mutex_lock_uninterruptible(&timer->call_lock);
		check(
			efi_providers_handoff_prepare_timeout(domain,50,&handoff)==ETIMEDOUT&&
				!handoff&&!domain->provider_calls,
			"a provider call lock held past the deadline cancels handoff without retaining reservations"
		);
		mutex_unlock(&timer->call_lock);
		bool reserved=false;
		mutex_lock_uninterruptible(&domain->provider_lock);
		for(list*l=list_first(domain->providers);l;l=list_next(l)){
			container_val(instance,l,efi_provider_instance,node);
			if(instance->handoff_reserved)reserved=true;
		}
		mutex_unlock(&domain->provider_lock);
		check(!reserved,"timed-out handoff leaves no provider marked as reserved");
		check(!efi_providers_handoff_prepare(domain,&handoff),
			"provider handoff succeeds after the callback releases its lock");
		check(!efi_providers_handoff_release(handoff)&&!domain->provider_calls,
			"release the retried provider handoff");
		handoff=NULL;
	}
	fixture->fail_prepare=true;
	check(efi_providers_handoff_prepare(domain,&handoff)==EIO&&!handoff&&!domain->provider_calls,
		"a display preparation failure unwinds every provider reservation and Runtime pin");
	fixture->fail_prepare=false;
	if(!check(!efi_providers_handoff_prepare(domain,&handoff),"reserve actual Runtime providers before the device snapshot"))goto done;
	if(scratch)check(!fixture->prepares,
		"a scratch GOP is excluded from the provider handoff");
	check(domain->provider_calls>0,"the prepared transaction retains provider lifetime");
	uint64_t arguments[4]={0};
	check(efi_provider_invoke(domain,EFI_PROVIDER_DISPLAY,EFI_DISPLAY_QUERY_MODE,arguments)==EFI_UNSUPPORTED,
		"new provider calls cannot mutate a prepared native framebuffer");
	check(!efi_providers_handoff_release(handoff)&&!domain->provider_calls,"release reopens providers and drops the Runtime activity pin");
	handoff=NULL;
	if (!check(!efi_providers_handoff_prepare(domain, &handoff),
		   "prepare a drained provider handoff for release failure propagation"))
		goto done;
	int drain_error = efi_providers_handoff_drain(handoff);

	check(!drain_error, "drain the provider handoff before release");
	fixture->fail_rollback = true;
	int release_error = efi_providers_handoff_release(handoff);
	bool released = !domain->provider_calls;

	check(release_error == EIO && released,
	      "provider release propagates rollback errors");
	handoff = NULL;
	fixture->fail_rollback = false;
	check(!display_endpoint_handoff_recover(fixture->display.endpoint),
	      "display recovery completes after the provider release error");
done:
	(void)efi_providers_handoff_release(handoff);
	check(!efi_domain_destroy(domain),"destroy the Runtime after handoff cancellation without retaining provider calls");
	efi_domain_unref(domain);
	if(retried||scratch)
		check(fixture->unreserves==(retried?1U:0U)&&fixture->unreserved==fixture->reserved,
			"destroying the GOP gives back exactly the scanout addresses it reserved");
}

/* A GOP whose scanout addresses cannot be reserved is published, but never
 * promised for native scanout across handoff. */
static void scratch_fallback(handoff_fixture*fixture,uint64_t id,int error,unsigned count,unsigned expected,const char*description){
	efi_domain*domain=efi_domain_create(id,EFI_EXECUTION_EL0);
	efi_provider_handoff*handoff=NULL;
	if(!check(domain!=NULL,"create a Runtime for a scratch GOP fallback"))return;
	fixture->refuse_count=count;
	fixture->refuse_error=error;
	fixture->reserves=fixture->unreserves=fixture->prepares=0;
	fixture->reserved=fixture->refused=0;
	if(check(!efi_execution_tables_create(domain),description)){
		check(fixture->reserves==expected&&!fixture->reserved&&fixture->refused,
			"the GOP stops offering framebuffers once reservation cannot succeed");
		efi_provider_discovery_stop(domain);
		check(!efi_providers_handoff_prepare(domain,&handoff)&&!fixture->prepares,
			"handoff does not scan a GOP framebuffer it could not reserve");
		check(!efi_providers_handoff_release(handoff),"release the scratch GOP handoff");
	}
	check(!efi_domain_destroy(domain),"destroy the Runtime with a scratch GOP");
	efi_domain_unref(domain);
	check(!fixture->unreserves,"a scratch GOP gives back no scanout reservation");
	fixture->refuse_count=0;
}

static int selftest(void){
	passed=failed=0;
	handoff_fixture*fixture=zalloc(sizeof(*fixture));
	mm_pinned_region*memory=mm_pinned_alloc(0);
	bool paused=false,display_registered=false;
	if(!check(fixture&&memory,"allocate native display transaction fixtures"))goto done;
	fixture->dev.data=&fixture->display;
	fixture->dev.driver=&test_driver.driver;
	fixture->scanout=fixture->pixels;
	spinlock_init(&fixture->dev.lock);
	spinlock_init(&fixture->dev.tx_lock);
	strlcpy(fixture->dev.id,"display-handoff-test",sizeof(fixture->dev.id));
	pause_other_discovery();
	paused=true;
	if(!check(!display_device_init(&fixture->display,&fixture->dev,fixture->pixels,sizeof(fixture->pixels),modes,ARRAY_SIZE(modes),0),
		"register the display endpoint used by the transaction"))goto done;
	display_registered=true;
	check(display_endpoint_handoff_supported(fixture->display.endpoint),"native framebuffer support requires a complete backend lifecycle");
	transactions(fixture,memory);
	provider_reservations(fixture);
	scratch_fallback(fixture,10,ENOMEM,1,1,"a reservation error other than in-use publishes a scratch GOP");
	scratch_fallback(fixture,11,EBUSY,~0U,8,"a GOP still in use after every retry is published as scratch");
	check(!display_device_unregister(&fixture->display),"remove the recovered display without leaking a hardware reference");
	display_registered=fixture->display.registered;
done:
	if(display_registered)(void)display_device_unregister(&fixture->display);
	if(paused)resume_other_discovery();
	mm_pinned_unref(memory);
	free(fixture);
	log_info("display handoff self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(display_handoff,"display-handoff","native framebuffer ownership, cancellation and recovery",selftest,SELFTEST_DEFAULT);

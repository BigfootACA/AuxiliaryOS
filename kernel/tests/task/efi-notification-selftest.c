/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-notify-test"
#include"../../uefi/domain/domain-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

typedef struct notification_result{
	uintn_t handle;
	uintn_t interface;
	efi_status status;
	unsigned calls;
}notification_result;

static efi_status capture(uintn_t handle,uintn_t interface,void*context){
	notification_result*result=context;
	result->handle=handle;
	result->interface=interface;
	result->calls++;
	return result->status;
}

static void capacity_tests(efi_domain*domain,uintn_t event,const efi_guid*guid){
	uintn_t*registrations=zalloc(EFI_PROTOCOL_LIMIT*sizeof(*registrations));
	uintn_t extra=0;
	efi_domain_info before={0},after={0};
	unsigned count=0;
	check(registrations!=NULL,"allocate the notification capacity snapshot outside the kernel stack");
	if(!registrations)return;
	efi_domain_query(domain,&before);
	for(unsigned i=0;i<EFI_PROTOCOL_LIMIT;i++){
		if(efi_protocol_register_notify(domain,guid,event,&registrations[i])!=EFI_SUCCESS)break;
		count++;
	}
	check(count==EFI_PROTOCOL_LIMIT,"the notification registry supports its declared capacity");
	check(
		efi_protocol_register_notify(domain,guid,event,&extra)==EFI_OUT_OF_RESOURCES,
		"the notification limit rejects excess registration without losing backing pages"
	);
	if(extra)efi_protocol_unregister_notify(domain,extra);
	for(unsigned i=0;i<count;i++)efi_protocol_unregister_notify(domain,registrations[i]);
	free(registrations);
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&before)==efi_domain_info_used_pages(&after),
		"notification limit rollback restores the page quota"
	);
}

static int efi_notification_selftest(void){
	const efi_guid protocol={0x2F9C64BB,0x9D52,0x4D1A,{0xAF,0x2E,0xB2,0xCD,0x01,0x07,0x1C,0x49}};
	const efi_guid other={0x2F9C64BC,0x9D52,0x4D1A,{0xAF,0x2E,0xB2,0xCD,0x01,0x07,0x1C,0x49}};
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0),*foreign=efi_domain_create(2,EFI_EXECUTION_EL0);
	uintn_t event=0,registration=0,second_registration=0,low=0,high=0,buffer=0;
	efi_domain_info before={0},after={0};
	notification_result result={.status=EFI_SUCCESS};
	passed=failed=0;
	check(domain&&foreign,"create independent notification registries");
	if(!domain||!foreign)goto done;
	efi_domain_query(domain,&before);
	check(efi_event_create(domain,0,0,0,0,&event)==EFI_SUCCESS,"create a manual event for protocol notification");
	check(efi_protocol_install(domain,&low,&other,0,true)==EFI_SUCCESS,"reserve an existing lower-address handle");
	if(!event||!low)goto done;
	check(
		efi_protocol_register_notify(foreign,&protocol,event,&registration)==EFI_INVALID_PARAMETER,
		"a Runtime cannot register notifications on a foreign event"
	);
	check(
		efi_protocol_register_notify(domain,&protocol,event,&registration)==EFI_SUCCESS,
		"RegisterProtocolNotify returns a domain-owned registration key"
	);
	if(!registration)goto done;
	check(efi_event_check(domain,event)==EFI_NOT_READY,"registration alone does not synthesize an installation signal");
	check(
		efi_protocol_notify_read(domain,registration,NULL,capture,&result)==EFI_NOT_FOUND&&!result.calls,
		"registration search is empty before any matching protocol is installed"
	);
	check(efi_protocol_install(domain,&high,&protocol,0,true)==EFI_SUCCESS,"install a matching marker interface");
	check(efi_event_check(domain,event)==EFI_SUCCESS,"protocol installation signals the registered event");
	check(
		efi_protocol_notify_read(foreign,registration,NULL,capture,&result)==EFI_INVALID_PARAMETER,
		"foreign registration keys cannot advance another Runtime's cursor"
	);
	check(
		efi_domain_free_pool(domain,registration)==EFI_INVALID_PARAMETER&&efi_domain_free_pages(domain,registration,1)==EFI_NOT_FOUND,
		"registration keys cannot be released through standard allocation APIs"
	);
	result.status=EFI_BUFFER_TOO_SMALL;
	check(
		efi_protocol_notify_read(domain,registration,NULL,capture,&result)==EFI_BUFFER_TOO_SMALL&&result.handle==high,
		"sizing a notification result retains the pending installation"
	);
	result.status=EFI_SUCCESS;
	check(
		efi_protocol_notify_read(domain,registration,NULL,capture,&result)==EFI_SUCCESS&&result.handle==high&&!result.interface,
		"retrying a short output returns the same handle and supports marker protocols"
	);
	check(efi_protocol_notify_read(domain,registration,NULL,capture,&result)==EFI_NOT_FOUND,"successful delivery advances the cursor");
	check(efi_protocol_install(domain,&low,&protocol,0,true)==EFI_SUCCESS&&low<high,"install the protocol on an older lower-address handle");
	result.status=EFI_INVALID_PARAMETER;
	check(
		efi_protocol_notify_read(domain,registration,NULL,capture,&result)==EFI_INVALID_PARAMETER&&result.handle==low,
		"failed result delivery preserves the lower-address installation"
	);
	result.status=EFI_SUCCESS;
	check(
		efi_protocol_notify_read(domain,registration,NULL,capture,&result)==EFI_SUCCESS&&result.handle==low,
		"installation order is independent of physical handle ordering"
	);
	check(efi_domain_allocate_pool(domain,efi_bs_data,32,&buffer)==EFI_SUCCESS,"allocate a replacement guest interface");
	if(!buffer)goto done;
	check(efi_protocol_modify(domain,high,&protocol,0,buffer,false)==EFI_SUCCESS,"reinstall the protocol on the same handle");
	check(efi_event_check(domain,event)==EFI_SUCCESS,"reinstallation signals registered events");
	check(
		efi_protocol_notify_read(domain,registration,&other,capture,&result)==EFI_INVALID_PARAMETER,
		"LocateProtocol validates the registration GUID"
	);
	check(
		efi_protocol_notify_read(domain,registration,&protocol,capture,&result)==EFI_SUCCESS&&result.handle==high&&result.interface==buffer,
		"reinstallation is visible after the previous delivery"
	);
	check(
		efi_protocol_register_notify(domain,&protocol,event,&second_registration)==EFI_SUCCESS,
		"a new registration can enumerate existing matching interfaces"
	);
	check(
		efi_protocol_notify_read(domain,second_registration,NULL,capture,&result)==EFI_SUCCESS&&result.handle==low&&
		efi_protocol_notify_read(domain,second_registration,NULL,capture,&result)==EFI_SUCCESS&&result.handle==high,
		"each registration has an independent sequence cursor"
	);
	check(efi_event_close(domain,event)==EFI_SUCCESS,"closing an event removes all its notification registrations");
	event=0;
	check(
		efi_protocol_notify_read(domain,registration,NULL,capture,&result)==EFI_INVALID_PARAMETER&&
		efi_protocol_notify_read(domain,second_registration,NULL,capture,&result)==EFI_INVALID_PARAMETER,
		"keys for a closed event cannot produce stale notifications"
	);
	check(efi_protocol_modify(domain,high,&protocol,buffer,0,true)==EFI_SUCCESS,"uninstall the replacement interface");
	check(efi_protocol_modify(domain,low,&protocol,0,0,true)==EFI_SUCCESS,"uninstall the lower-address interface");
	check(efi_protocol_modify(domain,low,&other,0,0,true)==EFI_SUCCESS,"release the remaining handle protocol");
	check(efi_domain_free_pool(domain,buffer)==EFI_SUCCESS,"release the caller-owned interface buffer");
	buffer=0;
	check(
		!efi_domain_query(domain,&after)&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"notification lifecycle returns every owned page"
	);
	efi_domain*capacity=efi_domain_create(12,EFI_EXECUTION_EL0);
	check(capacity!=NULL,"reserve enough physical pages for every notification registration key");
	if(capacity){
		uintn_t capacity_event=0;
		check(efi_event_create(capacity,0,0,0,0,&capacity_event)==EFI_SUCCESS,"create a notification capacity event");
		if(capacity_event)capacity_tests(capacity,capacity_event,&protocol);
		check(!efi_domain_destroy(capacity),"destroy the notification capacity domain");
		efi_domain_unref(capacity);
	}
done:
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if(foreign){
		(void)efi_domain_destroy(foreign);
		efi_domain_unref(foreign);
	}
	log_info("EFI notification self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_notification,"efi-notify","EFI protocol notification self test",efi_notification_selftest,SELFTEST_DEFAULT);

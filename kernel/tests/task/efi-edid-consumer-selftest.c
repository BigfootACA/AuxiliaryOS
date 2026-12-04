/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-edid-consumer-test"
#include"../../uefi/providers/display/display-private.h"
#include"../../../utils/efi-fixtures/edid-contract.h"
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void release(void*data){
	efi_domain_unref(data);
}

static bool execute(efi_domain*domain,const char*path){
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-edid-consumer",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"create native EDID driver lifecycle fixture"))return false;
	task*pin=task_get(child);
	int status=task_start(child),code=-1;
	bool success=false;
	if(status)user_task_discard(child);
	else success=!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS;
	task_put(pin);
	return check(success,"native EDID driver fixture returns success");
}

static bool contract_get(efi_domain*domain,efi_edid_fixture_contract**out){
	static const efi_guid guid=EFI_EDID_FIXTURE_GUID;
	uintn_t address=0;
	efi_edid_fixture_marker marker;
	if(efi_protocol_first(domain,&guid,&address)||mm_copy_from_user(domain->mm,&marker,address,sizeof(marker))||
		marker.signature!=EFI_EDID_FIXTURE_SIGNATURE||!marker.contract)return false;
	uintn_t base=mm_pinned_phys(domain->memory),start=(uintn_t)marker.contract;
	if(start<base||start-base>mm_pinned_size(domain->memory)-sizeof(**out))return false;
	*out=(void*)mm_phys_to_virt(start);
	return (*out)->signature==EFI_EDID_FIXTURE_SIGNATURE;
}

static bool active_byte(efi_domain*domain,uintn_t handle,uint8_t*value){
	uintn_t address=0;
	efi_edid_active_protocol active;
	if(efi_protocol_lookup(domain,handle,&gEfiEdidActiveProtocolGuid,&address)||
		mm_copy_from_user(domain->mm,&active,address,sizeof(active))||active.size<128||!active.edid)return false;
	return !mm_copy_from_user(domain->mm,value,(uintn_t)active.edid+12,1);
}

static bool wait_active(efi_domain*domain,uintn_t output,uint8_t byte){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when active_byte(domain,output,&actual)&&actual==byte OR !efi_event_live(domain)",__FILE__,__LINE__);
		do{
			uint8_t actual=0;
			if(active_byte(domain,output,&actual)&&actual==byte)return true;
			if(!efi_event_live(domain))return false;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool wait_processed(efi_domain*domain,efi_edid_fixture_contract*contract,uintn_t wanted){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when ready",__FILE__,__LINE__);
		do{
			if(__atomic_load_n(&contract->calls,__ATOMIC_ACQUIRE)>=wanted){
				efi_display_state*state=efi_provider_state(domain,EFI_PROVIDER_DISPLAY);
				bool ready=false;
				mutex_lock_uninterruptible(&state->devices_lock);
				for(list*l=list_first(state->devices);l;l=list_next(l)){
					container_val(device,l,efi_display_device,node);
					if(device->handle!=(uintn_t)contract->output)continue;
					mutex_lock_uninterruptible(&device->lock);
					ready=device->override_checked&&!device->override_request;
					mutex_unlock(&device->lock);
				}
				mutex_unlock(&state->devices_lock);
				if(ready)return true;
			}
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool change_mode(efi_domain*domain,efi_edid_fixture_contract*contract,efi_edid_fixture_mode mode){
	uintn_t interface=0;
	if(efi_protocol_lookup(domain,(uintn_t)contract->driver,&gEfiEdidOverrideProtocolGuid,&interface))return false;
	uintn_t wanted=__atomic_load_n(&contract->calls,__ATOMIC_ACQUIRE)+1;
	contract->mode=mode;
	if(efi_protocol_modify(domain,(uintn_t)contract->driver,&gEfiEdidOverrideProtocolGuid,interface,interface,false))return false;
	return wait_processed(domain,contract,wanted);
}

static void destroy(efi_domain*domain){
	if(!domain)return;
	check(!efi_domain_terminate(domain),"terminate EDID test Runtime");
	efi_domain_info info={0};
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
		do{
			if(!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages&&!domain->regions,
		"all callback parameters, Pool results, EDID payload and framebuffer pages are reclaimed");
	efi_domain_unref(domain);
}

static void consumer_test(void){
	efi_domain*a=efi_domain_create(10,EFI_EXECUTION_EL0),*b=efi_domain_create(10,EFI_EXECUTION_EL0);
	efi_edid_fixture_contract*contract=NULL;
	if(!check(a&&b&&!efi_execution_tables_create(a)&&!efi_execution_tables_create(b),"prepare two independent EDID Runtimes"))goto done;
	if(!execute(a,"/efi/edid-probe.efi")||!check(contract_get(a,&contract),"locate native resident DXE contract"))goto done;
	if(!check(wait_processed(a,contract,1)&&wait_active(a,(uintn_t)contract->output,77),
		"resident GetEdid runs without a foreground App and updates only its Runtime"))goto done;
	check(!contract->errors,"GetEdid receives This, ChildHandle address and all three output arguments");
	uintn_t payload=contract->allocated;
	check(payload&&efi_domain_free_pool(a,payload)==EFI_INVALID_PARAMETER,"callee-allocated EDID Pool is consumed exactly once");
	mutex_lock_uninterruptible(&a->lock);
	bool no_app=!a->active;
	mutex_unlock(&a->lock);
	check(no_app,"all GetEdid calls continue after the loading App has exited");
	uintn_t interface=0;
	(void)efi_protocol_lookup(a,(uintn_t)contract->output,&gEfiEdidDiscoveredProtocolGuid,&interface);
	efi_edid_discovered_protocol discovered;
	(void)mm_copy_from_user(a->mm,&discovered,interface,sizeof(discovered));
	uint8_t original=0;
	check(discovered.size>=128&&!mm_copy_from_user(a->mm,&original,(uintn_t)discovered.edid+12,1)&&original!=77,
		"guest EDID never rewrites the genuine discovered source");
	uintn_t peer[16];
	size_t count=efi_protocol_handles(b,&gEfiEdidActiveProtocolGuid,peer,ARRAY_SIZE(peer));
	bool unchanged=true;
	for(size_t i=0;i<MIN(count,ARRAY_SIZE(peer));i++){
		uint8_t value=0;
		if(active_byte(b,peer[i],&value)&&value==77)unchanged=false;
	}
	check(count&&unchanged,"a peer Runtime's Active EDID remains the real backend EDID");
	check(change_mode(a,contract,EFI_EDID_FIXTURE_DONT_OVERRIDE)&&wait_active(a,(uintn_t)contract->output,original),
		"DXE DONT_OVERRIDE preserves valid backend EDID after protocol reinstall");
	check(change_mode(a,contract,EFI_EDID_FIXTURE_BAD_CHECKSUM)&&wait_active(a,(uintn_t)contract->output,original),
		"malformed DXE EDID is rejected and its Pool result is released");
	check(efi_domain_free_pool(a,contract->allocated)==EFI_INVALID_PARAMETER,"malformed returned Pool is not leaked");
	uintn_t foreign=0;
	(void)efi_domain_allocate_pool(b,efi_bs_data,128,&foreign);
	contract->foreign=foreign;
	check(change_mode(a,contract,EFI_EDID_FIXTURE_FOREIGN)&&wait_active(a,(uintn_t)contract->output,original),
		"foreign Runtime returned pointer cannot become active EDID");
	check(!efi_domain_free_pool(b,foreign),"foreign Pool allocation is preserved after invalid override output");
	check(change_mode(a,contract,EFI_EDID_FIXTURE_UNSUPPORTED)&&wait_active(a,(uintn_t)contract->output,original),
		"unsupported override retains discovered EDID");
	uintn_t override=0;
	(void)efi_protocol_lookup(a,(uintn_t)contract->driver,&gEfiEdidOverrideProtocolGuid,&override);
	contract->mode=EFI_EDID_FIXTURE_DELAY;
	contract->entered=contract->release=false;
	check(!efi_protocol_modify(a,(uintn_t)contract->driver,&gEfiEdidOverrideProtocolGuid,override,override,false),
		"reinstall starts an override that remains in guest code");
	selftest_wait_while(!__atomic_load_n(&contract->entered,__ATOMIC_ACQUIRE))task_msleep(1);
	check(__atomic_load_n(&contract->entered,__ATOMIC_ACQUIRE),"running override can call nested Stall without holding provider locks");
	efi_image_record*record=efi_image_find_get(a,(uintn_t)contract->driver);
	mutex_lock_uninterruptible(&a->lock);
	bool pinned=record&&record->calls>0;
	mutex_unlock(&a->lock);
	check(pinned,"executing GetEdid pins the resident driver's image against unload");
	efi_image_unref(record);
	uintn_t wanted=__atomic_load_n(&contract->calls,__ATOMIC_ACQUIRE)+1;
	contract->mode=EFI_EDID_FIXTURE_UNSUPPORTED;
	check(!efi_protocol_modify(a,(uintn_t)contract->driver,&gEfiEdidOverrideProtocolGuid,override,override,false),
		"protocol change cancels a running request without freeing its parameters");
	__atomic_store_n(&contract->release,true,__ATOMIC_RELEASE);
	check(wait_processed(a,contract,wanted)&&wait_active(a,(uintn_t)contract->output,original),
		"cancelled stale GetEdid result drains and cannot overwrite a newer policy");
	check(change_mode(a,contract,EFI_EDID_FIXTURE_VALID)&&wait_active(a,(uintn_t)contract->output,77),
		"valid replacement can resume after rejected and unsupported versions");
	uintn_t output=(uintn_t)contract->output;
	check(execute(a,"/efi/edid-unload.efi"),"native Unload removes override protocols and contract");
	contract=NULL;
	check(wait_active(a,output,original),"uninstall and driver unload restore backend EDID without stale calls");
done:
	destroy(a);
	destroy(b);
}

static void fault_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	efi_edid_fixture_contract*contract=NULL;
	if(!check(domain!=NULL,"create fault-contained DXE EDID Runtime"))return;
	if(execute(domain,"/efi/edid-probe.efi")&&contract_get(domain,&contract)&&wait_processed(domain,contract,1)){
		uintn_t interface=0;
		(void)efi_protocol_lookup(domain,(uintn_t)contract->driver,&gEfiEdidOverrideProtocolGuid,&interface);
		contract->mode=EFI_EDID_FIXTURE_FAULT;
		check(!efi_protocol_modify(domain,(uintn_t)contract->driver,&gEfiEdidOverrideProtocolGuid,interface,interface,false),
			"schedule actual guest fault in GetEdid");
		efi_domain_info info={0};
		{
			selftest_wait _do_wait=selftest_wait_begin("loop exit when info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
			do{
				(void)efi_domain_query(domain,&info);
				if(info.state==EFI_DOMAIN_DEAD)break;
				task_msleep(1);
			}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
		}
		check(info.state==EFI_DOMAIN_DEAD,"unrecoverable GetEdid guest fault destroys its Runtime and leaves host alive");
	}
	destroy(domain);
}

static int edid_consumer_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/edid-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	consumer_test();
	fault_test();
	log_info("EFI EDID consumer self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	efi_edid_consumer,"efi-edid-consumer","Native resident EFI EDID Override consumer",
	edid_consumer_selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_EXPLICIT
);

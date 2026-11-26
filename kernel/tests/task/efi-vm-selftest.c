/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "efi-vm-test"
#include<kernel/firmware/efi-domain.h>
#include<kernel/task/task.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/pinned.h>
#include<kernel/virt/engine.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/mm/vma.h>
#include"../../uefi/domain/domain-private.h"
#include"../../uefi/domain/watchdog.h"
#include"../../uefi/execution/execution-private.h"
#include"../../../utils/efi-fixtures/el1-contract.h"
#include<errno.h>
#include<string.h>

static unsigned passed,failed;
typedef struct provider_warning_capture{unsigned hvc_warnings;}provider_warning_capture;

static bool capture_provider_warning(log_level level,const char*text,size_t length,void*data){
	provider_warning_capture*capture=data;
	(void)length;
	if(level==LOG_WARNING&&strstr(text,"ARM64 guest HVC ESR"))capture->hvc_warnings++;
	return true;
}

static void check(bool success,const char*description){
	if(success)passed++;
	else{failed++;log_error("FAIL: %s",description);}
}

struct vm_acpi_view{
	efi_domain*domain;
	bool outside;
};

static int read_vm_acpi(void*data,uint64_t address,void*buffer,size_t size){
	struct vm_acpi_view*view=data;
	uint64_t base=mm_pinned_phys(view->domain->memory),length=mm_pinned_size(view->domain->memory);
	if(address<base||size>length||address-base>length-size){
		view->outside=true;
		return EACCES;
	}
	return mm_copy_from_user(view->domain->physical_mm,buffer,address,size);
}

static void check_vm_acpi(efi_domain*domain){
	const efi_guid acpi={0x8868E871,0xE4F1,0x11D3,{0xBC,0x22,0x00,0x80,0xC7,0x3C,0x88,0x81}};
	int error=efi_execution_tables_create(domain);
	check(!error,"create EFI system tables for the VM");
	if(error)return;
	uint64_t root=0;
	const efi_execution_tables*tables=(const void*)mm_phys_to_virt(domain->tables);
	for(size_t i=0;i<tables->system.entries;i++)if(!memcmp(&tables->configuration[i].guid,&acpi,sizeof(acpi)))
		root=(uintn_t)tables->configuration[i].table;
	check(root!=0,"publish an ACPI 2.0 root for the VM");
	if(!root)return;
	struct vm_acpi_view view={.domain=domain};
	bool readable=!acpi_source_walk(root,read_vm_acpi,NULL,&view)&&!view.outside;
	check(readable,"validate ACPI checksums and links without accessing host memory");
	if(!readable)return;
	uint64_t uart=0;
	check(!efi_configuration_console(domain,&uart)&&uart==0x09000000,
		"SPCR points to the guest PL011");
	acpi_rsdp rsdp;
	acpi_header xsdt;
	bool valid=!read_vm_acpi(&view,root,&rsdp,sizeof(rsdp))&&
		!read_vm_acpi(&view,rsdp.xsdt,&xsdt,sizeof(xsdt))&&
		xsdt.length==sizeof(xsdt)+4*sizeof(uint64_t);
	bool seen[4]={0};
	const char*const expected[]={"FACP","APIC","GTDT","SPCR"};
	for(size_t i=0;valid&&i<ARRAY_SIZE(seen);i++){
		uint64_t entry;
		acpi_header header;
		valid=!read_vm_acpi(&view,rsdp.xsdt+sizeof(xsdt)+i*sizeof(entry),&entry,sizeof(entry))&&
			!read_vm_acpi(&view,entry,&header,sizeof(header));
		if(!valid)break;
		size_t slot=0;
		while(slot<ARRAY_SIZE(expected)&&memcmp(header.signature,expected[slot],4))slot++;
		valid=slot<ARRAY_SIZE(seen)&&!seen[slot];
		if(valid)seen[slot]=true;
	}
	check(valid&&!view.outside,"VM XSDT omits host-only device tables");
}

static void release_context(void*context){efi_domain_unref(context);}

static void run(const char*path,int expected,uint64_t timeout,bool retry,bool prepare_failure,bool activation_failure){
	efi_domain*domain=efi_domain_create_handoff(10,EFI_EXECUTION_EL1,EFI_HANDOFF_VM,timeout);
	check(domain!=NULL,"create an isolated EFI VM");
	if(!domain)return;
	mm_pinned_region*host=NULL;
	uint64_t canary=UINT64_C(0x4259574d5f484f53);
	if(strstr(path,"foreign")){
		host=mm_pinned_alloc(0);
		check(host!=NULL,"reserve a real forbidden host frame");
		if(host){
			*(uint64_t*)mm_pinned_data(host)=canary;
			uintn_t address=0,handle=0;
			efi_status status=efi_domain_allocate_pool(domain,efi_bs_data,sizeof(efi_el1_foreign),&address);
			mm_struct*mm=efi_domain_mm_get(domain);
			efi_el1_foreign parameter={.address=mm_pinned_phys(host)};
			const efi_guid guid=EFI_EL1_FOREIGN_GUID;
			check(status==EFI_SUCCESS&&mm&&!mm_copy_to_user(mm,address,&parameter,sizeof(parameter))&&
				efi_protocol_install(domain,&handle,&guid,address,true)==EFI_SUCCESS,"publish only the host physical address");
			mm_unref(mm);
		}
	}
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-vm",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_context);
	check(child!=NULL,"load actual EFI VM EBS fixture");
	if(child){
		provider_warning_capture capture={0};
		log_backend*backend=NULL;
		if(strstr(path,"provider-flood"))backend=log_register_flush_cb_no_replay(
			"efi-vm-provider-flood",LOG_WARNING,capture_provider_warning,&capture);
		if(strstr(path,"provider-flood"))check(backend!=NULL,"capture provider flood warnings");
		efi_watchdog_info before={0};
		bool injected=prepare_failure||activation_failure;
		if(injected){
			check(efi_watchdog_set(domain,600,UINT64_C(0x10001),NULL,0)==EFI_SUCCESS&&
				efi_watchdog_query(domain,&before,NULL,0)==EFI_SUCCESS&&before.armed,
				"arm watchdog before injected VM handoff failure");
			if(prepare_failure)domain->vm_test_prepare_failure=true;
			if(activation_failure)domain->vm_test_activation_failure=true;
		}
		if(retry)domain->vm_test_refresh_failures=1;
		task*pin=task_get(child);
		int code=-1,error=task_start(child);
		if(error)user_task_discard(child);
		else error=task_join_handoff(child,&code);
		if(backend){
			check(!log_unregister_flush_cb(backend),"remove provider flood warning capture");
			log_info("EFI VM provider flood: 16 calls, %u HVC warning lines",capture.hvc_warnings);
			check(capture.hvc_warnings==0,"provider calls do not emit HVC warnings");
		}
		if(!injected)check(!error&&code==expected,"VM exit or timeout returns without retiring the host");
		efi_status expected_status=prepare_failure?EFI_OUT_OF_RESOURCES:activation_failure?EFI_DEVICE_ERROR:!expected?EFI_SUCCESS:strstr(path,"foreign")?EFI_ACCESS_DENIED:EFI_TIMEOUT;
		check(pin->image_status_valid&&pin->image_status==expected_status,"VM exit reports the precise guest failure or shutdown");
		if(retry)check(domain->vm_test_refresh_attempts>=2&&!domain->vm_test_refresh_failures,
			"transient identity refresh is retried after revocation");
		if(injected){
			efi_watchdog_info after={0};
			check(efi_watchdog_query(domain,&after,NULL,0)==EFI_SUCCESS&&after.armed&&
				after.generation==before.generation&&after.deadline==before.deadline,
				"injected VM handoff failure preserves the armed watchdog");
			spinlock_lock(&domain->discovery_lock);
			bool discovery=domain->discovery_present&&!domain->discovery_stopping;
			spinlock_unlock(&domain->discovery_lock);
			spinlock_lock(&domain->event_lock);
			bool dispatcher=!domain->dispatcher_stopping;
			spinlock_unlock(&domain->event_lock);
			check(discovery&&dispatcher,"injected VM handoff failure leaves discovery and dispatcher available");
			uintn_t event=0;
			bool event_usable=efi_event_create(domain,0,0,0,0,&event)==EFI_SUCCESS&&
				efi_event_signal(domain,event)==EFI_SUCCESS&&efi_event_check(domain,event)==EFI_SUCCESS;
			if(event)efi_event_close(domain,event);
			check(event_usable,"event services remain usable after injected VM handoff failure");
			efi_domain_info info={0};
			check(!efi_domain_query(domain,&info)&&info.runtime_phase==EFI_DOMAIN_BOOT_SERVICES,
				"failed activation returns the domain to Boot Services");
			efi_system_table system={0};
			bool boot_services=!mm_copy_from_user(domain->mm,&system,domain->tables,sizeof(system))&&
				system.boot_services!=NULL;
			check(boot_services,"failed activation leaves the boot-services table published");
			char*retry_argv[]={"/efi/vm-attributes.efi",NULL};
			task*retry_child=user_task_create_format_args("efi-vm-retry",retry_argv[0],retry_argv,NULL,
				"efi-arm64",efi_domain_ref(domain),release_context);
			bool retried=false;
			if(retry_child){
				task*retry_pin=task_get(retry_child);
				int retry_code=-1,retry_error=task_start(retry_child);
				if(retry_error)user_task_discard(retry_child);
				else retry_error=task_join_handoff(retry_child,&retry_code);
				retried=!retry_error&&!retry_code&&retry_pin->image_status_valid&&retry_pin->image_status==EFI_SUCCESS;
				task_put(retry_pin);
			}
			check(retried,"retry uses the same VM services and shuts down successfully");
		}
		task_put(pin);
	}
	efi_domain_terminate(domain);
	efi_domain_unref(domain);
	if(host)check(*(uint64_t*)mm_pinned_data(host)==canary,"guest write to a host frame was denied by Stage-2");
	mm_pinned_unref(host);
}

static int selftest(void){
	virt_engine_info engine;
	uint64_t before=timer_read_milliseconds();
	efi_domain*domain=efi_domain_create_handoff(10,EFI_EXECUTION_AUTO,EFI_HANDOFF_VM,0);
	if(virt_engine_query(VIRT_ENGINE_AUTO,&engine)){
		check(!domain&&errno==ENOTSUP,"VM handoff is explicitly unsupported without an owned EL2 engine");
		check(timer_read_milliseconds()>=before,"host timer survives unsupported VM creation");
		log_info("EFI VM handoff unsupported: no owned EL2 engine");
		goto done;
	}
	check(domain!=NULL,"create VM with the selected engine");
	if(!domain)goto done;
	log_info("EFI VM handoff uses virt engine %u",engine.kind);
	efi_domain_info info;
	check(!efi_domain_query(domain,&info)&&info.handoff==EFI_HANDOFF_VM&&info.execution==EFI_EXECUTION_EL1,
		"VM execution and handoff are independent domain properties");
	mm_pinned_region*host=mm_pinned_alloc(0);
	check(host!=NULL,"reserve a host-only canary");
	efi_memory_descriptor map[16];
	size_t count=ARRAY_SIZE(map);
	uintn_t key;
	bool private=efi_domain_get_memory_map(domain,map,&count,&key)==EFI_SUCCESS;
	for(size_t i=0;private&&i<count;i++){
		uint64_t start=map[i].physical_start.uintn,end=start+map[i].pages*PAGE_SIZE;
		private=start>=info.physical_start&&end<=info.physical_start+info.pages*PAGE_SIZE;
		if(host)private&=mm_pinned_phys(host)<start||mm_pinned_phys(host)>=end;
	}
	check(private&&count==1,"VM memory map contains only its own reserved RAM");
	uintn_t forbidden=host?mm_pinned_phys(host):0;
	check(host&&efi_domain_allocate_pages(domain,allocate_address,efi_bs_data,1,&forbidden)!=EFI_SUCCESS,
		"AllocateAddress cannot claim a host-owned frame");
	mm_pinned_unref(host);
	uintn_t image=0;
	check(efi_domain_allocate_image(domain,efi_loader_code,4,&image)==EFI_SUCCESS&&
		efi_domain_protect_owned(domain,image,1,efi_loader_code,VM_READ|VM_EXEC)==EFI_SUCCESS&&
		efi_domain_protect_owned(domain,image+PAGE_SIZE,3,efi_loader_code,VM_READ|VM_WRITE)==EFI_SUCCESS,
		"load an EFI image with different section protections");
	count=ARRAY_SIZE(map);
	bool covered=false;
	if(efi_domain_get_memory_map(domain,map,&count,&key)==EFI_SUCCESS)for(size_t i=0;i<count;i++){
		if(map[i].physical_start.uintn==image&&map[i].pages==4&&map[i].type==efi_loader_code)covered=true;
	}
	check(covered,"VM GetMemoryMap keeps code and BSS in one loaded-image allocation");
	check_vm_acpi(domain);
	efi_domain_terminate(domain);
	efi_domain_unref(domain);
	run("/efi/vm-exit.efi",0,1000,false,true,false);
	run("/efi/vm-exit.efi",0,1000,false,false,true);
	run("/efi/vm-exit.efi",0,1000,false,false,false);
	run("/efi/vm-provider-exit.efi",0,1000,false,false,false);
	run("/efi/vm-provider-flood.efi",0,5000,false,false,false);
	run("/efi/vm-provider-bad.efi",0,1000,false,false,false);
	run("/efi/vm-attributes.efi",0,1000,false,false,false);
	run("/efi/vm-attributes.efi",0,1000,true,false,false);
	run("/efi/vm-spin.efi",1,100,false,false,false);
	run("/efi/vm-foreign.efi",1,1000,false,false,false);
	run("/efi/vm-exit.efi",0,1000,false,false,false);
	check(timer_read_milliseconds()>=before,"host timer remains live after guest teardown and recreation");
done:
	log_info("EFI VM self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_vm,"efi-vm","EFI VM handoff and host preservation",selftest,SELFTEST_ALLOW_ENODEV);

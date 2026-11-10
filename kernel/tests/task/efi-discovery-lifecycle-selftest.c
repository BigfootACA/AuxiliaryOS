/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"efi-discovery-selftest-private.h"
#include"../../../utils/efi-fixtures/dispatch-contract.h"
#undef TAG
#define TAG "efi-discovery-test"

typedef enum discovery_lifecycle_case{
	DISCOVERY_DESTROY,
	DISCOVERY_TERMINATE_DEFAULT,
	DISCOVERY_FAULT_DEFAULT,
}discovery_lifecycle_case;

static bool arm_fault(efi_domain*domain){
	static const efi_guid guid=EFI_DISPATCH_PROTOCOL_GUID;
	uintn_t interface=0;
	dispatch_marker_protocol marker={0};
	if(efi_protocol_first(domain,&guid,&interface)||mm_copy_from_user(domain->mm,&marker,interface,sizeof(marker)))return false;
	if(marker.signature!=EFI_DISPATCH_CONTRACT_SIGNATURE||!marker.contract)return false;
	uintn_t address=(uintn_t)marker.contract,base=mm_pinned_phys(domain->memory);
	size_t size=mm_pinned_size(domain->memory);
	if(address<base||address-base>size||sizeof(dispatch_contract)>size-(address-base))return false;
	if(efi_event_set_timer(domain,(uintn_t)marker.event,timer_cancel,0))return false;
	bool inactive=false;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when inactive",__FILE__,__LINE__);
		do{
			spinlock_lock(&domain->event_lock);
			inactive=!domain->callback_active;
			spinlock_unlock(&domain->event_lock);
			if(inactive)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	if(!inactive)return false;
	dispatch_contract*contract=(void*)mm_phys_to_virt(address);
	unsigned fault_after=contract->callback_calls+1;
	if(mm_copy_to_user(domain->mm,address+offsetof(dispatch_contract,fault_after),&fault_after,sizeof(fault_after)))return false;
	return !efi_event_set_timer(domain,(uintn_t)marker.event,timer_relative,10000);
}

static bool refs_drained(efi_domain*domain){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when __atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1",__FILE__,__LINE__);
		do{
			if(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static void idle_test(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!efi_discovery_test_check(domain!=NULL,"create a Runtime for an idle discovery worker"))return;
	efi_discovery_test_check(!efi_execution_tables_create(domain),"initial service preparation starts an idle deferred discovery worker");
	efi_discovery_test_check(!efi_domain_destroy(domain),"explicit destroy stops an idle discovery worker");
	efi_discovery_test_check(efi_discovery_test_state(domain,EFI_DOMAIN_DEAD)&&refs_drained(domain),"idle worker drops its task/domain references exactly once");
	efi_domain_unref(domain);
}

static void gated_test(discovery_lifecycle_case scenario){
	bool is_default=scenario!=DISCOVERY_DESTROY,fault=scenario==DISCOVERY_FAULT_DEFAULT;
	efi_discovery_test_disk*disk=efi_discovery_test_disk_create(2+(unsigned)scenario);
	efi_domain*domain=NULL,*replacement=NULL;
	efi_domain_info before={0},after={0};
	efi_discovery_test_job job={.operation=is_default?EFI_DISCOVERY_TEST_TERMINATE:EFI_DISCOVERY_TEST_DESTROY};
	task*child=NULL;
	if(!efi_discovery_test_check(disk!=NULL,"register disposable media for destruction during discovery"))goto done;
	domain=is_default?efi_domain_default_get():efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!efi_discovery_test_check(domain!=NULL,"get a Runtime for a blocked background discovery"))goto done;
	if(is_default){
		const char*producer=fault?"/efi/dispatch-producer.efi":"/efi/discovery-producer.efi";
		if(!efi_discovery_test_execute(domain,producer))goto done;
	}else if(!efi_discovery_test_check(!efi_execution_tables_create(domain),"create service tables before a blocked background probe"))goto done;
	efi_domain_query(domain,&before);
	efi_discovery_test_gate_arm(disk);
	efi_discovery_test_expose(disk);
	if(!efi_discovery_test_check(efi_discovery_test_gate_wait(disk),"background discovery reaches the controllable BIO gate"))goto done;
	job.domain=domain;
	if(fault){
		if(!efi_discovery_test_check(arm_fault(domain),"arm an actual resident guest fault while background discovery is blocked"))goto done;
	}else if(!(child=efi_discovery_test_job_start(&job)))goto done;
	bool dying=efi_discovery_test_state(domain,EFI_DOMAIN_DYING);
	efi_discovery_test_check(
		dying&&(fault||!__atomic_load_n(&job.done,__ATOMIC_ACQUIRE)),
		"destroy or fatal image cleanup enters DYING and waits for background I/O"
	);
	efi_table_header header={0};
	efi_discovery_test_check(
		dying&&!mm_copy_from_user(domain->mm,&header,domain->tables,sizeof(header))&&header.sign==EFI_SYSTEM_TABLE_SIGNATURE,
		"service mappings remain valid until the gated discovery callback has drained"
	);
	if(is_default){
		replacement=efi_domain_default_get();
		efi_discovery_test_check(
			replacement&&replacement!=domain&&!efi_domain_query(replacement,&after)&&after.state==EFI_DOMAIN_LIVE&&after.generation==before.generation+1,
			"a dying default Runtime gets an independent replacement while old I/O drains"
		);
	}
	efi_discovery_test_gate_release(disk);
	bool finished=fault?efi_discovery_test_state(domain,EFI_DOMAIN_DEAD):efi_discovery_test_job_wait(&job);
	efi_discovery_test_check(finished&&(fault||!job.result),"ordered Runtime destruction finishes after releasing background I/O");
	if(finished&&child){
		(void)task_join(child,NULL);
		task_put(child);
		child=NULL;
	}
	efi_discovery_test_check(efi_discovery_test_state(domain,EFI_DOMAIN_DEAD),"background work cannot leave an aborted Runtime permanently DYING");
	if(!is_default)efi_discovery_test_check(refs_drained(domain),"gated worker and registry references are fully reclaimed");
	if(replacement)(void)efi_discovery_test_execute(replacement,"/efi/probe.efi");
done:
	efi_discovery_test_gate_release(disk);
	if(child){
		(void)task_join(child,NULL);
		task_put(child);
	}
	if(domain){
		(void)efi_domain_terminate(domain);
		(void)efi_discovery_test_state(domain,EFI_DOMAIN_DEAD);
		efi_domain_unref(domain);
	}
	if(replacement)efi_domain_unref(replacement);
	efi_discovery_test_check(!efi_discovery_test_disk_destroy(disk),"destroyed Runtime leaves no references to its former media");
}

void efi_discovery_lifecycle_tests(void){
	idle_test();
	gated_test(DISCOVERY_DESTROY);
	gated_test(DISCOVERY_TERMINATE_DEFAULT);
	gated_test(DISCOVERY_FAULT_DEFAULT);
}

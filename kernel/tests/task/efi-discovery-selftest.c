/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"efi-discovery-selftest-private.h"
#include<efi/protocols/block_io.h>
#undef TAG
#define TAG "efi-discovery-test"

static unsigned passed,failed;

bool efi_discovery_test_check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static bool wait_reads(efi_discovery_test_disk*disk){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when efi_discovery_test_reads(disk)",__FILE__,__LINE__);
		do{
			if(efi_discovery_test_reads(disk))return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static bool configure_consumer(efi_domain*domain,unsigned wanted){
	discovery_contract contract;
	uintn_t address=0;
	if(!efi_discovery_test_contract(domain,&contract,&address))return false;
	return !mm_copy_to_user(domain->mm,address+offsetof(discovery_contract,wanted_volumes),&wanted,sizeof(wanted));
}

static void verify_protocols(efi_domain*domain,const discovery_contract*contract){
	static const efi_guid filesystem_guid=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
	static const efi_guid block_guid=EFI_BLOCK_IO_PROTOCOL_GUID;
	for(unsigned i=0;i<contract->observed_volumes&&i<EFI_DISCOVERY_DEVICE_LIMIT;i++){
		uintn_t handle=(uintn_t)contract->seen_devices[i],interface=0;
		efi_discovery_test_check(
			!efi_protocol_lookup(domain,handle,&filesystem_guid,&interface)&&interface&&
			!efi_protocol_lookup(domain,handle,&block_guid,&interface)&&interface,
			"autonomous FAT notification names the real BlockIo/SimpleFilesystem handle"
		);
	}
	efi_discovery_test_check(
		!contract->callback_errors&&contract->state==DISCOVERY_OBSERVED&&contract->last_status==EFI_SUCCESS&&
		contract->marked_events>=contract->observed_volumes&&contract->callback_events&&contract->notified_handles,
		"resident callback drains the notification cursor and reads real marker files"
	);
}

static void busy_media_app_test(void){
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	if(!efi_discovery_test_check(domain!=NULL,"create an unrelated App Runtime while an unmounted FAT volume is busy"))return;
	efi_discovery_test_check(
		efi_discovery_test_execute(domain,"/efi/probe.efi"),
		"temporarily busy FAT discovery does not prevent an unrelated native EFI App from executing"
	);
	(void)efi_domain_terminate(domain);
	efi_discovery_test_check(efi_discovery_test_state(domain,EFI_DOMAIN_DEAD),"a Runtime with deferred initial discovery drains normally");
	efi_domain_unref(domain);
}

static void autonomous_test(void){
	efi_domain*domains[2]={0};
	efi_discovery_test_disk*disks[2]={0};
	discovery_contract contracts[2]={0};
	bool claimed=false;
	efi_discovery_test_job reset={.operation=EFI_DISCOVERY_TEST_RESET};
	task*reset_task=NULL;
	unsigned char claim;
	for(unsigned i=0;i<ARRAY_SIZE(domains);i++){
		domains[i]=efi_domain_create(10,EFI_EXECUTION_EL0);
		if(!efi_discovery_test_check(domains[i]!=NULL,"create independent Runtime views for hotplug notification"))goto done;
		if(!efi_discovery_test_execute(domains[i],"/efi/discovery-producer.efi"))goto done;
		mutex_lock_uninterruptible(&domains[i]->lock);
		bool no_app=!domains[i]->active;
		mutex_unlock(&domains[i]->lock);
		efi_discovery_test_check(no_app,"producer exited before any new FAT media is registered");
		if(!efi_discovery_test_check(configure_consumer(domains[i],2),"require two separately discovered FAT media per resident driver"))goto done;
	}
	disks[0]=efi_discovery_test_disk_create(0);
	if(!efi_discovery_test_check(disks[0]!=NULL,"register disposable FAT media after foreground Apps have exited"))goto done;
	efi_discovery_test_gate_arm(disks[0]);
	efi_discovery_test_expose(disks[0]);
	if(!efi_discovery_test_check(efi_discovery_test_gate_wait(disks[0]),"inventory change starts a background disk probe without an EFI call"))goto done;
	for(unsigned i=0;i<16;i++)blk_disk_notify_policy_change(&disks[0]->storage.disk);
	efi_discovery_test_check(true,"repeated inventory updates return while the background BIO is gated");
	for(unsigned i=0;i<ARRAY_SIZE(domains);i++){
		bool unread=efi_discovery_test_contract(domains[i],&contracts[i],NULL)&&!contracts[i].observed_volumes;
		efi_discovery_test_check(unread,"SFS is not prematurely installed before its FAT probe finishes");
	}
	efi_discovery_test_gate_release(disks[0]);
	for(unsigned i=0;i<ARRAY_SIZE(domains);i++){
		if(!efi_discovery_test_check(
			efi_discovery_test_observed(domains[i],1,&contracts[i]),
			"orphan resident DXE receives SFS notification and reads the hotplugged volume"
		))goto done;
		verify_protocols(domains[i],&contracts[i]);
	}
	disks[1]=efi_discovery_test_disk_create(1);
	if(!efi_discovery_test_check(disks[1]!=NULL,"register a second real FAT media for a transient claim"))goto done;
	if(!efi_discovery_test_check(!blk_claim(&disks[1]->storage.disk,&claim),"hold a temporary exclusive filesystem claim"))goto done;
	claimed=true;
	efi_discovery_test_expose(disks[1]);
	if(!efi_discovery_test_check(wait_reads(disks[1]),"background discovery probes media whose FAT claim is temporarily busy"))goto done;
	reset.disk=disks[1];
	if(!(reset_task=efi_discovery_test_job_start(&reset)))goto done;
	bool returned=efi_discovery_test_job_wait(&reset);
	efi_discovery_test_check(returned&&!reset.result,"a Reset observer returns inside its active queue without recursively probing it");
	if(returned){
		(void)task_join(reset_task,NULL);
		task_put(reset_task);
		reset_task=NULL;
	}
	busy_media_app_test();
	uint64_t generation=blk_registry_generation();
	blk_release(&disks[1]->storage.disk,&claim);
	claimed=false;
	efi_discovery_test_check(generation==blk_registry_generation(),"releasing the temporary claim generates no inventory notification");
	for(unsigned i=0;i<ARRAY_SIZE(domains);i++){
		if(!efi_discovery_test_check(
			efi_discovery_test_observed(domains[i],2,&contracts[i]),
			"deferred retry discovers the released FAT claim without foreground services"
		))goto done;
		verify_protocols(domains[i],&contracts[i]);
	}
	efi_discovery_test_check(
		contracts[0].seen_devices[0]!=contracts[1].seen_devices[0]&&contracts[0].seen_devices[1]!=contracts[1].seen_devices[1]&&
		contracts[0].seen_devices[0]!=contracts[0].seen_devices[1]&&contracts[1].seen_devices[0]!=contracts[1].seen_devices[1],
		"coalescing preserves each media and independent per-Runtime handle identities"
	);
	for(unsigned i=0;i<ARRAY_SIZE(domains);i++){
		(void)efi_discovery_test_execute(domains[i],"/efi/discovery-consumer.efi");
		efi_discovery_test_check(efi_discovery_test_idle(domains[i]),"consumer unload closes the final resident cursor and event dispatcher");
	}
done:
	for(unsigned i=0;i<ARRAY_SIZE(disks);i++)efi_discovery_test_gate_release(disks[i]);
	if(claimed)blk_release(&disks[1]->storage.disk,&claim);
	if(reset_task){
		(void)task_join(reset_task,NULL);
		task_put(reset_task);
	}
	for(unsigned i=0;i<ARRAY_SIZE(domains);i++)if(domains[i]){
		(void)efi_domain_terminate(domains[i]);
		efi_discovery_test_check(efi_discovery_test_state(domains[i],EFI_DOMAIN_DEAD),"hotplug Runtime terminates without a background reference cycle");
		efi_domain_unref(domains[i]);
	}
	for(unsigned i=0;i<ARRAY_SIZE(disks);i++)
		efi_discovery_test_check(!efi_discovery_test_disk_destroy(disks[i]),"hotplug disk releases all probe, callback and provider pins");
}

static int efi_discovery_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/discovery-producer.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	passed=failed=0;
	autonomous_test();
	efi_discovery_lifecycle_tests();
	log_info("EFI discovery self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_discovery,"efi-discovery","autonomous EFI media discovery self test",efi_discovery_selftest,SELFTEST_ALLOW_ENODEV);

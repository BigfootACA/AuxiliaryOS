/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"efi-discovery-selftest-private.h"
#include<stdio.h>
#undef TAG
#define TAG "efi-discovery-test"

#define EFI_DISCOVERY_TEST_MAJOR 248U

static int discovery_submit(gendisk*disk,bio*request){
	efi_discovery_test_disk*fixture=container_of(disk->private,efi_discovery_test_disk,storage);
	spinlock_lock(&fixture->lock);
	if(request->op==BIO_READ){
		fixture->reads++;
		if(fixture->gate_armed){
			fixture->gate_armed=false;
			fixture->gate_entered=fixture->gate_waiting=true;
			wait_queue_wake_all(&fixture->wait);
			while(!fixture->gate_released){
				int r=wait_queue_wait_guarded(&fixture->wait,&fixture->lock);
				if(r){
					fixture->gate_waiting=false;
					spinlock_unlock(&fixture->lock);
					return r;
				}
			}
			fixture->gate_waiting=false;
		}
	}
	spinlock_unlock(&fixture->lock);
	return fixture->original_ops->submit(disk,request);
}

static int discovery_flush(gendisk*disk){
	efi_discovery_test_disk*fixture=container_of(disk->private,efi_discovery_test_disk,storage);
	return fixture->original_ops->flush(disk);
}

static int discovery_reset(gendisk*disk,bool extended){
	(void)extended;
	efi_discovery_test_disk*fixture=container_of(disk->private,efi_discovery_test_disk,storage);
	/* This observer runs inside the active BIO queue, before Reset completes. */
	blk_disk_notify_policy_change(disk);
	spinlock_lock(&fixture->lock);
	fixture->resets++;
	fixture->reset_returned=true;
	spinlock_unlock(&fixture->lock);
	return 0;
}

static const block_device_operations discovery_ops={
	.submit=discovery_submit,
	.flush=discovery_flush,
	.reset=discovery_reset,
};

efi_discovery_test_disk*efi_discovery_test_disk_create(unsigned index){
	efi_discovery_test_disk*fixture=zalloc(sizeof(*fixture));
	fat_test_mount mount={0};
	file*marker=NULL;
	int r=ENOMEM;
	if(!fixture)return NULL;
	if((r=fat_test_disk_init(&fixture->storage,FAT_KIND_12)))goto fail;
	if((r=fat_test_mount_open(&fixture->storage,&mount)))goto fail;
	if((r=fat_test_create(mount.root,"efi-discovery.marker",&marker)))goto fail;
	static const char content[]=EFI_DISCOVERY_MARKER_DATA;
	size_t written=0;
	r=file_write(marker,content,sizeof(content),&written);
	if(!r&&written!=sizeof(content))r=EIO;
	file_unref(marker);
	marker=NULL;
	int closed=fat_test_mount_close(&mount);
	if(!r)r=closed;
	if(r)goto fail;
	spinlock_init(&fixture->lock);
	fixture->wait=(wait_queue)wait_queue_initiator("efi-discovery-gate");
	gendisk*disk=&fixture->storage.disk;
	fixture->original_ops=disk->ops;
	disk->ops=&discovery_ops;
	disk->registered=false;
	disk->no_media=true;
	disk->removable=true;
	disk->dev=makedev(EFI_DISCOVERY_TEST_MAJOR,index);
	snprintf(disk->name,sizeof(disk->name),"efi-discovery-%u",index);
	if((r=add_disk(disk)))goto fail;
	return fixture;
fail:
	file_unref(marker);
	if(mount.fs)(void)fat_test_mount_close(&mount);
	fat_test_disk_destroy(&fixture->storage);
	free(fixture);
	errno=r;
	return NULL;
}

int efi_discovery_test_disk_destroy(efi_discovery_test_disk*fixture){
	if(!fixture)return 0;
	efi_discovery_test_gate_release(fixture);
	int r;
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when r!=EBUSY",__FILE__,__LINE__);
		do{
			r=del_disk(&fixture->storage.disk);
			if(r!=EBUSY)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	if(r)return r;
	fat_test_disk_destroy(&fixture->storage);
	free(fixture);
	return 0;
}

void efi_discovery_test_expose(efi_discovery_test_disk*fixture){
	gendisk*disk=&fixture->storage.disk;
	spinlock_lock(&disk->lifetime_lock);
	disk->no_media=false;
	spinlock_unlock(&disk->lifetime_lock);
	blk_disk_notify_change(disk);
}

void efi_discovery_test_gate_arm(efi_discovery_test_disk*fixture){
	spinlock_lock(&fixture->lock);
	fixture->gate_armed=true;
	fixture->gate_entered=fixture->gate_released=false;
	spinlock_unlock(&fixture->lock);
}

void efi_discovery_test_gate_release(efi_discovery_test_disk*fixture){
	if(!fixture)return;
	spinlock_lock(&fixture->lock);
	fixture->gate_released=true;
	wait_queue_wake_all(&fixture->wait);
	spinlock_unlock(&fixture->lock);
}

bool efi_discovery_test_gate_wait(efi_discovery_test_disk*fixture){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when entered",__FILE__,__LINE__);
		do{
			spinlock_lock(&fixture->lock);
			bool entered=fixture->gate_entered;
			spinlock_unlock(&fixture->lock);
			if(entered)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

unsigned efi_discovery_test_reads(efi_discovery_test_disk*fixture){
	spinlock_lock(&fixture->lock);
	unsigned reads=fixture->reads;
	spinlock_unlock(&fixture->lock);
	return reads;
}

static void context_release(void*data){
	efi_domain_unref(data);
}

bool efi_discovery_test_execute(efi_domain*domain,const char*path){
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-discovery-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),context_release);
	if(!efi_discovery_test_check(child!=NULL,"create a native EFI discovery fixture task"))return false;
	task*pin=task_get(child);
	int r=task_start(child),code=-1;
	bool success=false;
	efi_discovery_test_check(!r,"start the native EFI discovery fixture");
	if(r)user_task_discard(child);
	else{
		success=!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS;
		efi_discovery_test_check(success,"native discovery fixture returns EFI_SUCCESS");
	}
	task_put(pin);
	return success;
}

bool efi_discovery_test_contract(efi_domain*domain,discovery_contract*contract,uintn_t*address){
	static const efi_guid guid=EFI_DISCOVERY_PROTOCOL_GUID;
	uintn_t interface=0;
	discovery_marker_protocol marker;
	if(efi_protocol_first(domain,&guid,&interface)||mm_copy_from_user(domain->mm,&marker,interface,sizeof(marker)))return false;
	if(marker.signature!=EFI_DISCOVERY_CONTRACT_SIGNATURE||!marker.contract)return false;
	uintn_t at=(uintn_t)marker.contract,base=mm_pinned_phys(domain->memory);
	size_t size=mm_pinned_size(domain->memory);
	if(at<base||at-base>size||sizeof(*contract)>size-(at-base))return false;
	const discovery_contract*shared=(void*)mm_phys_to_virt(at);
	(void)__atomic_load_n(&shared->observed_volumes,__ATOMIC_ACQUIRE);
	if(mm_copy_from_user(domain->mm,contract,at,sizeof(*contract))||contract->signature!=EFI_DISCOVERY_CONTRACT_SIGNATURE)return false;
	if(address)*address=at;
	return true;
}

bool efi_discovery_test_observed(efi_domain*domain,unsigned wanted,discovery_contract*contract){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when efi_discovery_test_contract(domain,contract,NULL)&&contract->observed_volumes>=wanted OR !efi_event_live(domain)",__FILE__,__LINE__);
		do{
			if(efi_discovery_test_contract(domain,contract,NULL)&&contract->observed_volumes>=wanted)return true;
			if(!efi_event_live(domain))return false;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
}

bool efi_discovery_test_state(efi_domain*domain,efi_domain_state wanted){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when !efi_domain_query(domain,&info)&&info.state==wanted",__FILE__,__LINE__);
		do{
			efi_domain_info info;
			if(!efi_domain_query(domain,&info)&&info.state==wanted)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

bool efi_discovery_test_idle(efi_domain*domain){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when empty",__FILE__,__LINE__);
		do{
			spinlock_lock(&domain->event_lock);
			bool empty=!domain->dispatcher_present&&!domain->callback_active;
			spinlock_unlock(&domain->event_lock);
			if(empty)return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}

static int job_run(void*data){
	efi_discovery_test_job*job=data;
	__atomic_store_n(&job->entered,true,__ATOMIC_RELEASE);
	switch(job->operation){
		case EFI_DISCOVERY_TEST_DESTROY:job->result=efi_domain_destroy(job->domain);break;
		case EFI_DISCOVERY_TEST_TERMINATE:job->result=efi_domain_terminate(job->domain);break;
		case EFI_DISCOVERY_TEST_RESET:job->result=blk_reset(&job->disk->storage.disk,false);break;
	}
	__atomic_store_n(&job->done,true,__ATOMIC_RELEASE);
	return 0;
}

task*efi_discovery_test_job_start(efi_discovery_test_job*job){
	task*child=task_create_kernel_ex("efi-discovery-job",job_run,job,TASK_PRIORITY_DEFAULT,false);
	if(!efi_discovery_test_check(child!=NULL,"create a concurrent discovery lifecycle operation"))return NULL;
	task*pin=task_get(child);
	int r=task_start(child);
	efi_discovery_test_check(!r,"start a concurrent discovery lifecycle operation");
	if(!r)return pin;
	task_put(pin);
	task_free(child);
	return NULL;
}

bool efi_discovery_test_job_wait(efi_discovery_test_job*job){
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when __atomic_load_n(&job->done,__ATOMIC_ACQUIRE)",__FILE__,__LINE__);
		do{
			if(__atomic_load_n(&job->done,__ATOMIC_ACQUIRE))return true;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	return false;
}
